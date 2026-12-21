#include "price_ladder.hpp"
#include <cmath>
#include <cstring>


PriceLadder::PriceLadder(double min_price, double max_price, double tick_size,
                         std::size_t max_orders)
    : min_price_(min_price)
    , tick_size_(tick_size)
    , num_levels_(static_cast<int32_t>((max_price - min_price) / tick_size) + 1)
    , best_ask_idx_(num_levels_)
    , order_cap_(max_orders)
{
    bids_.resize(num_levels_);
    asks_.resize(num_levels_);
    order_level_.assign(max_orders, -1);
    order_nodes_.resize(max_orders);
}

int32_t PriceLadder::priceToIdx(double price) const noexcept {
    return static_cast<int32_t>((price - min_price_) / tick_size_ + 0.5);
}

double PriceLadder::idxToPrice(int32_t idx) const noexcept {
    return min_price_ + idx * tick_size_;
}

void PriceLadder::updateBestBid() noexcept {
    while (best_bid_idx_ >= 0 && bids_[best_bid_idx_].empty())
        --best_bid_idx_;
}

void PriceLadder::updateBestAsk() noexcept {
    while (best_ask_idx_ < num_levels_ && asks_[best_ask_idx_].empty())
        ++best_ask_idx_;
}

bool PriceLadder::insert(Order* order) {
    int32_t idx = priceToIdx(order->price);
    if (idx < 0 || idx >= num_levels_) {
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

    if (level.empty()) {
        level.head = order_idx;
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
    order_level_[order->id % order_cap_] = idx;
    return true;
}

bool PriceLadder::canFill(Side side, double price, int32_t qty) const {
    int32_t available = 0;
    if (side == Side::BUY) {
        int32_t limit_idx = priceToIdx(price);
        for (int32_t i = best_ask_idx_; i <= limit_idx && i < num_levels_; ++i) {
            available += asks_[i].total_qty;
            if (available >= qty) return true;
        }
    } else {
        int32_t limit_idx = priceToIdx(price);
        for (int32_t i = best_bid_idx_; i >= limit_idx && i >= 0; --i) {
            available += bids_[i].total_qty;
            if (available >= qty) return true;
        }
    }
    return false;
}

PriceLadder::Snapshot PriceLadder::snapshot() const {
    Snapshot s;
    if (best_bid_idx_ >= 0) {
        s.best_bid  = idxToPrice(best_bid_idx_);
        s.bid_depth = bids_[best_bid_idx_].total_qty;
    }
    if (best_ask_idx_ < num_levels_) {
        s.best_ask  = idxToPrice(best_ask_idx_);
        s.ask_depth = asks_[best_ask_idx_].total_qty;
    }
    return s;
}

bool PriceLadder::empty() const noexcept {
    return best_bid_idx_ < 0 && best_ask_idx_ >= num_levels_;
}
