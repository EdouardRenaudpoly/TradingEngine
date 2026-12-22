#include "price_ladder.hpp"
#include <cmath>
#include <cstring>
#include <bit>


PriceLadder::PriceLadder(double min_price, double max_price, double tick_size,
                         std::size_t max_orders)
    : min_price_cents_(static_cast<int32_t>(std::round(min_price * 100.0)))
    , tick_cents_(static_cast<int32_t>(std::round(tick_size * 100.0)))
    , inv_tick_cents_(1.0 / tick_cents_)
    , num_levels_(static_cast<int32_t>(std::round((max_price - min_price) / tick_size)) + 1)
    , best_ask_idx_(num_levels_)
    , order_cap_(max_orders)
{
    bids_.resize(num_levels_);
    asks_.resize(num_levels_);
    order_level_.assign(max_orders, -1);
    order_pool_idx_.assign(max_orders, 0xFFFFFFFFu);
    order_nodes_.resize(max_orders);

    // Initialize bitmaps: (num_levels_ + 63) / 64 uint64_t words needed
    int32_t bitmap_words = (num_levels_ + 63) / 64;
    bid_bitmap_.resize(bitmap_words, 0);
    ask_bitmap_.resize(bitmap_words, 0);
}

int32_t PriceLadder::priceToIdx(int32_t price_cents) const noexcept {
    return static_cast<int32_t>((price_cents - min_price_cents_) * inv_tick_cents_ + 0.5);
}

int32_t PriceLadder::idxToPrice(int32_t idx) const noexcept {
    return min_price_cents_ + idx * tick_cents_;
}

// Inline helpers for bitmap manipulation
void setLevelBitmap(std::vector<uint64_t>& bitmap, int32_t idx) noexcept {
    if (idx >= 0) bitmap[idx / 64] |= (1ULL << (idx % 64));
}

void clearLevelBitmap(std::vector<uint64_t>& bitmap, int32_t idx) noexcept {
    if (idx >= 0) bitmap[idx / 64] &= ~(1ULL << (idx % 64));
}

void PriceLadder::updateBestBid() noexcept {
    // Bitmap-accelerated linear scan: skip entire 64-level blocks
    while (best_bid_idx_ >= 0) {
        int32_t word_idx = best_bid_idx_ / 64;
        uint64_t word = bid_bitmap_[word_idx];

        if (word != 0) {
            // This block has at least one non-empty level
            // Scan down from best_bid_idx_ to find it
            for (int32_t i = best_bid_idx_; i >= word_idx * 64; --i) {
                if (!bids_[i].empty()) {
                    best_bid_idx_ = i;
                    return;
                }
            }
            // Block was emptied while we were checking, skip to previous block
            best_bid_idx_ = (word_idx - 1) * 64 + 63;
        } else {
            // Entire block is empty, skip it
            best_bid_idx_ = (word_idx - 1) * 64 + 63;
        }
    }
    best_bid_idx_ = -1;
}

void PriceLadder::updateBestAsk() noexcept {
    // Bitmap-accelerated linear scan: skip entire 64-level blocks
    while (best_ask_idx_ < num_levels_) {
        int32_t word_idx = best_ask_idx_ / 64;
        if (word_idx >= static_cast<int32_t>(ask_bitmap_.size())) {
            best_ask_idx_ = num_levels_;
            return;
        }

        uint64_t word = ask_bitmap_[word_idx];

        if (word != 0) {
            // This block has at least one non-empty level
            // Scan up from best_ask_idx_ to find it
            int32_t block_end = std::min(num_levels_, (word_idx + 1) * 64);
            for (int32_t i = best_ask_idx_; i < block_end; ++i) {
                if (!asks_[i].empty()) {
                    best_ask_idx_ = i;
                    return;
                }
            }
            // Block was emptied while checking, skip to next block
            best_ask_idx_ = (word_idx + 1) * 64;
        } else {
            // Entire block is empty, skip it
            best_ask_idx_ = (word_idx + 1) * 64;
        }
    }
    best_ask_idx_ = num_levels_;
}

bool PriceLadder::insert(Order* order) {
    int32_t idx = priceToIdx(order->price_cents);
    if (idx < 0 || idx >= num_levels_) [[unlikely]] {
        order->status = OrderStatus::REJECTED;
        return false;
    }

    uint32_t order_idx = order_to_idx(order);
    order->next_in_level = 0xFFFFFFFFu;
    Level& level = (order->side == Side::BUY) ? bids_[idx] : asks_[idx];

    // Initialize OrderNode
    OrderNode& node = order_nodes_[order_idx];
    node.prev_in_queue = level.tail;
    node.next_in_queue = 0xFFFFFFFFu;

    if (level.empty()) [[likely]] {
        level.head = order_idx;
        // Mark level as non-empty in bitmap
        setLevelBitmap((order->side == Side::BUY) ? bid_bitmap_ : ask_bitmap_, idx);
    } else {
        idx_to_order(level.tail)->next_in_level = order_idx;
        order_nodes_[level.tail].next_in_queue = order_idx;
    }
    level.tail = order_idx;
    level.total_qty += order->remaining;

    if (order->side == Side::BUY) {
        if (idx > best_bid_idx_) best_bid_idx_ = idx;
    } else {
        if (idx < best_ask_idx_) best_ask_idx_ = idx;
    }
    uint32_t order_slot = order->id & 0xFFFF;  // Use lower 16 bits (actual pool index)
    order_level_[order_slot] = idx;
    order_pool_idx_[order_slot] = order_idx;  // Store pool index for O(1) cancel
    return true;
}

bool PriceLadder::canFill(Side side, int32_t price_cents, int32_t qty) const {
    int32_t available = 0;
    if (side == Side::BUY) {
        int32_t limit_idx = priceToIdx(price_cents);
        for (int32_t i = best_ask_idx_; i <= limit_idx && i < num_levels_; ++i) {
            available += asks_[i].total_qty;
            if (available >= qty) [[likely]] return true;
        }
    } else {
        int32_t limit_idx = priceToIdx(price_cents);
        for (int32_t i = best_bid_idx_; i >= limit_idx && i >= 0; --i) {
            available += bids_[i].total_qty;
            if (available >= qty) [[likely]] return true;
        }
    }
    return false;
}

PriceLadder::Snapshot PriceLadder::snapshot() const {
    Snapshot s;
    if (best_bid_idx_ >= 0) [[likely]] {
        s.best_bid_cents  = idxToPrice(best_bid_idx_);
        s.bid_depth = bids_[best_bid_idx_].total_qty;
    }
    if (best_ask_idx_ < num_levels_) [[likely]] {
        s.best_ask_cents  = idxToPrice(best_ask_idx_);
        s.ask_depth = asks_[best_ask_idx_].total_qty;
    }
    return s;
}

bool PriceLadder::empty() const noexcept {
    return best_bid_idx_ < 0 && best_ask_idx_ >= num_levels_;
}
