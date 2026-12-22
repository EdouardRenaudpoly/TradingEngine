#pragma once
#include "order_types.hpp"
#include <vector>
#include <algorithm>
#include <cstring>
#include <type_traits>

class PriceLadder {
public:
    struct Snapshot {
        int32_t best_bid_cents = 0;  // Price in cents
        int32_t best_ask_cents = 0;  // Price in cents
        int32_t bid_depth      = 0;
        int32_t ask_depth      = 0;

        int32_t spread_cents()  const noexcept { return best_ask_cents - best_bid_cents; }
        int32_t mid_cents()     const noexcept { return (best_bid_cents + best_ask_cents) / 2; }

        float imbalance() const noexcept {
            int32_t total = bid_depth + ask_depth;
            return total > 0
                ? static_cast<float>(bid_depth - ask_depth) / total
                : 0.0f;
        }
    };

    // max_orders must equal the memory pool capacity: order_id % max_orders is
    // collision-free because the pool recycles a slot only after its order is done.
    explicit PriceLadder(double      min_price  = 0.0,
                         double      max_price  = 500.0,
                         double      tick_size  = 0.01,
                         std::size_t max_orders = 65536);

    bool insert(Order* order);

    // F = std::nullptr_t (default): callback path is eliminated at compile time.
    // Avoids std::function heap allocation and virtual dispatch on the hot path.
    template<typename F = std::nullptr_t>
    bool cancel(uint64_t order_id, F on_removed = nullptr);

    template<typename F = std::nullptr_t>
    std::vector<Trade> match(Order* aggressive_order = nullptr, F on_filled = nullptr);

    // Overload for renewal loop: takes Side by value (order pointer may be deallocated)
    template<typename F = std::nullptr_t>
    std::vector<Trade> matchWithSide(Side aggressive_side, F on_filled = nullptr);

    template<typename F = std::nullptr_t>
    std::vector<Trade> matchMarket(Order* order, F on_filled = nullptr);

    bool     canFill(Side side, int32_t price_cents, int32_t qty) const;
    Snapshot snapshot() const;
    bool     empty()    const noexcept;

    void setOrderStorage(Order* storage) noexcept { order_storage_ = storage; }

private:
    struct Level {
        uint32_t head      = 0xFFFFFFFFu;
        uint32_t tail      = 0xFFFFFFFFu;
        int32_t  total_qty = 0;

        bool empty() const noexcept { return head == 0xFFFFFFFFu; }
    };

    struct OrderNode {
        uint32_t prev_in_queue = 0xFFFFFFFFu;
        uint32_t next_in_queue = 0xFFFFFFFFu;
    };

    std::vector<Level> bids_;
    std::vector<Level> asks_;

    // Bitmap for fast best-bid/ask search: O(log n) instead of O(n) linear scan
    // Each bit represents one price level. Used by updateBestBid/updateBestAsk.
    std::vector<uint64_t> bid_bitmap_;  // Bitmap of non-empty bid levels
    std::vector<uint64_t> ask_bitmap_;  // Bitmap of non-empty ask levels

    // Flat array replacing unordered_map: direct index instead of hash lookup per fill.
    // Sentinel -1 means slot is unused. Safe modular indexing: see constructor note.
    std::vector<int32_t> order_level_;     // Maps order_id % order_cap_ -> price_level_idx
    std::vector<uint32_t> order_pool_idx_; // Maps order_id % order_cap_ -> pool_index (for O(1) cancel)
    std::size_t          order_cap_;

    // OrderNode for O(1) cancel: stores prev/next indices in queue
    std::vector<OrderNode> order_nodes_;

    // Pool storage pointer for index-based FIFO traversal
    Order* order_storage_ = nullptr;

    int32_t min_price_cents_ = 0;  // Min price in cents
    int32_t tick_cents_      = 0;  // Tick size in cents
    double  inv_tick_cents_  = 0.0;// Precomputed 1 / tick_cents_
    int32_t num_levels_      = 0;
    int32_t best_bid_idx_    = -1;
    int32_t best_ask_idx_    = 0;

    // Helper functions for index-based operations
    uint32_t order_to_idx(Order* o) const noexcept {
        return static_cast<uint32_t>(o - order_storage_);
    }
    Order* idx_to_order(uint32_t idx) const noexcept {
        return &order_storage_[idx];
    }

    int32_t priceToIdx(int32_t price_cents) const noexcept;
    int32_t idxToPrice(int32_t idx)  const noexcept;
    void    updateBestBid()                noexcept;
    void    updateBestAsk()                noexcept;

    // Bitmap manipulation helpers (inline for template use)
    void setLevelBitmap(std::vector<uint64_t>& bitmap, int32_t idx) const noexcept {
        if (idx >= 0) bitmap[idx / 64] |= (1ULL << (idx % 64));
    }
    void clearLevelBitmap(std::vector<uint64_t>& bitmap, int32_t idx) const noexcept {
        if (idx >= 0) bitmap[idx / 64] &= ~(1ULL << (idx % 64));
    }
};

// ── Template implementations ───────────────────────────────────────────────────

template<typename F>
bool PriceLadder::cancel(uint64_t order_id, F on_removed) {
    // ID format: (generation << 16) | actual_pool_idx
    // Extract pool index (lower 16 bits) for direct lookup
    uint32_t order_slot = order_id & 0xFFFF;  // Extract lower 16 bits for indexing
    if (order_slot >= order_cap_) return false;

    int32_t& slot = order_level_[order_slot];
    if (slot == -1) return false;

    uint32_t order_idx = order_pool_idx_[order_slot];
    if (order_idx == 0xFFFFFFFFu) return false;

    Order* order = idx_to_order(order_idx);
    if (order->id != order_id) return false;  // Safety check: verify generation matches

    int32_t price_idx = slot;
    slot = -1;
    order_pool_idx_[order_slot] = 0xFFFFFFFFu;

    Level& level = (order->side == Side::BUY) ? bids_[price_idx] : asks_[price_idx];
    Side   side  = order->side;

    // O(1) unlink using OrderNode
    OrderNode& node = order_nodes_[order_idx];
    uint32_t prev_idx = node.prev_in_queue;
    uint32_t next_idx = node.next_in_queue;

    // Unlink from queue
    if (prev_idx != 0xFFFFFFFFu) {
        idx_to_order(prev_idx)->next_in_level = next_idx;
        order_nodes_[prev_idx].next_in_queue = next_idx;
    } else {
        level.head = next_idx;
    }

    if (next_idx != 0xFFFFFFFFu) {
        order_nodes_[next_idx].prev_in_queue = prev_idx;
    } else {
        level.tail = prev_idx;
    }

    level.total_qty -= order->remaining;
    order->status = OrderStatus::CANCELLED;
    order->next_in_level = 0xFFFFFFFFu;

    if (level.empty()) {
        clearLevelBitmap((side == Side::BUY) ? bid_bitmap_ : ask_bitmap_, price_idx);
        if (side == Side::BUY) updateBestBid();
        else                   updateBestAsk();
    }

    if constexpr (!std::is_null_pointer_v<std::decay_t<F>>)
        on_removed(order);
    return true;
}

template<typename F>
std::vector<Trade> PriceLadder::match(Order* aggressive_order, F on_filled) {
    std::vector<Trade> trades;

    while (best_bid_idx_ >= 0 &&
           best_ask_idx_ < num_levels_ &&
           best_bid_idx_ >= best_ask_idx_) {


        Level& bid_lvl = bids_[best_bid_idx_];
        Level& ask_lvl = asks_[best_ask_idx_];

        Order* bid = idx_to_order(bid_lvl.head);
        Order* ask = idx_to_order(ask_lvl.head);

        int32_t filled             = std::min(bid->remaining, ask->remaining);
        // Execute at resting order price: if aggressive is BUY, use ASK price (resting order)
        int32_t exec_price_cents   = (aggressive_order && aggressive_order->side == Side::BUY)
                                        ? idxToPrice(best_ask_idx_)   // Aggressive BUY matches resting ASK
                                        : idxToPrice(best_bid_idx_);  // Aggressive SELL or unknown matches resting BID

        Trade t;
        t.buyer_id        = bid->trader_id;
        t.seller_id       = ask->trader_id;
        t.price_cents     = exec_price_cents;
        t.quantity        = filled;
        t.timestamp_ns    = bid->timestamp_ns;
        std::memcpy(t.symbol, bid->symbol, 8);
        trades.push_back(t);

        bid->remaining    -= filled;
        ask->remaining    -= filled;
        bid_lvl.total_qty -= filled;
        ask_lvl.total_qty -= filled;

        if (bid->remaining == 0) {
            bid->status = OrderStatus::FILLED;
            uint32_t bid_slot = bid->id & 0xFFFF;  // Use lower 16 bits
            order_level_[bid_slot] = -1;
            order_pool_idx_[bid_slot] = 0xFFFFFFFFu;
            bid_lvl.head = bid->next_in_level;
            if (bid_lvl.head != 0xFFFFFFFFu) {
                order_nodes_[bid_lvl.head].prev_in_queue = 0xFFFFFFFFu;
            }
            if (bid_lvl.empty()) {
                bid_lvl.tail = 0xFFFFFFFFu;
                clearLevelBitmap(bid_bitmap_, best_bid_idx_);
                updateBestBid();
            }
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>)
                on_filled(bid);
        } else {
            bid->status = OrderStatus::PARTIAL;
        }

        if (ask->remaining == 0) {
            ask->status = OrderStatus::FILLED;
            uint32_t ask_slot = ask->id & 0xFFFF;  // Use lower 16 bits
            order_level_[ask_slot] = -1;
            order_pool_idx_[ask_slot] = 0xFFFFFFFFu;
            ask_lvl.head = ask->next_in_level;
            if (ask_lvl.head != 0xFFFFFFFFu) {
                order_nodes_[ask_lvl.head].prev_in_queue = 0xFFFFFFFFu;
            }
            if (ask_lvl.empty()) {
                ask_lvl.tail = 0xFFFFFFFFu;
                clearLevelBitmap(ask_bitmap_, best_ask_idx_);
                updateBestAsk();
            }
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>)
                on_filled(ask);
        } else {
            ask->status = OrderStatus::PARTIAL;
        }
    }

    return trades;
}

// Overload for renewal loop: takes Side by value instead of Order* (order may be deallocated)
template<typename F>
std::vector<Trade> PriceLadder::matchWithSide(Side aggressive_side, F on_filled) {
    std::vector<Trade> trades;

    while (best_bid_idx_ >= 0 &&
           best_ask_idx_ < num_levels_ &&
           best_bid_idx_ >= best_ask_idx_) {

        Level& bid_lvl = bids_[best_bid_idx_];
        Level& ask_lvl = asks_[best_ask_idx_];

        Order* bid = idx_to_order(bid_lvl.head);
        Order* ask = idx_to_order(ask_lvl.head);

        int32_t filled             = std::min(bid->remaining, ask->remaining);
        // Execute at resting order price: if aggressive is BUY, use ASK price (resting order)
        int32_t exec_price_cents   = (aggressive_side == Side::BUY)
                                        ? idxToPrice(best_ask_idx_)   // Aggressive BUY matches resting ASK
                                        : idxToPrice(best_bid_idx_);  // Aggressive SELL matches resting BID

        Trade t;
        t.buyer_id        = bid->trader_id;
        t.seller_id       = ask->trader_id;
        t.price_cents     = exec_price_cents;
        t.quantity        = filled;
        t.timestamp_ns    = bid->timestamp_ns;
        std::memcpy(t.symbol, bid->symbol, 8);
        trades.push_back(t);

        bid->remaining    -= filled;
        ask->remaining    -= filled;
        bid_lvl.total_qty -= filled;
        ask_lvl.total_qty -= filled;

        if (bid->remaining == 0) {
            bid->status = OrderStatus::FILLED;
            uint32_t bid_slot = bid->id & 0xFFFF;  // Use lower 16 bits
            order_level_[bid_slot] = -1;
            order_pool_idx_[bid_slot] = 0xFFFFFFFFu;
            bid_lvl.head = bid->next_in_level;
            if (bid_lvl.head != 0xFFFFFFFFu) {
                order_nodes_[bid_lvl.head].prev_in_queue = 0xFFFFFFFFu;
            }
            if (bid_lvl.empty()) {
                bid_lvl.tail = 0xFFFFFFFFu;
                clearLevelBitmap(bid_bitmap_, best_bid_idx_);
                updateBestBid();
            }
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>)
                on_filled(bid);
        } else {
            bid->status = OrderStatus::PARTIAL;
        }

        if (ask->remaining == 0) {
            ask->status = OrderStatus::FILLED;
            uint32_t ask_slot = ask->id & 0xFFFF;  // Use lower 16 bits
            order_level_[ask_slot] = -1;
            order_pool_idx_[ask_slot] = 0xFFFFFFFFu;
            ask_lvl.head = ask->next_in_level;
            if (ask_lvl.head != 0xFFFFFFFFu) {
                order_nodes_[ask_lvl.head].prev_in_queue = 0xFFFFFFFFu;
            }
            if (ask_lvl.empty()) {
                ask_lvl.tail = 0xFFFFFFFFu;
                clearLevelBitmap(ask_bitmap_, best_ask_idx_);
                updateBestAsk();
            }
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>)
                on_filled(ask);
        } else {
            ask->status = OrderStatus::PARTIAL;
        }
    }

    return trades;
}

template<typename F>
std::vector<Trade> PriceLadder::matchMarket(Order* order, F on_filled) {
    std::vector<Trade> trades;

    while (order->remaining > 0) {
        Level*  passive_lvl        = nullptr;
        int32_t exec_price_cents   = 0;
        bool    is_buy             = (order->side == Side::BUY);

        if (is_buy) {
            if (best_ask_idx_ >= num_levels_) break;
            passive_lvl = &asks_[best_ask_idx_];
            exec_price_cents = idxToPrice(best_ask_idx_);
        } else {
            if (best_bid_idx_ < 0) break;
            passive_lvl = &bids_[best_bid_idx_];
            exec_price_cents = idxToPrice(best_bid_idx_);
        }

        Order*  passive = idx_to_order(passive_lvl->head);
        int32_t filled  = std::min(order->remaining, passive->remaining);

        Trade t;
        t.buyer_id      = is_buy ? order->trader_id : passive->trader_id;
        t.seller_id     = is_buy ? passive->trader_id : order->trader_id;
        t.price_cents   = exec_price_cents;
        t.quantity      = filled;
        t.timestamp_ns  = order->timestamp_ns;
        std::memcpy(t.symbol, order->symbol, 8);
        trades.push_back(t);

        order->remaining       -= filled;
        passive->remaining     -= filled;
        passive_lvl->total_qty -= filled;

        if (passive->remaining == 0) {
            passive->status = OrderStatus::FILLED;
            order_level_[passive->id & 0xFFFF] = -1;  // Use lower 16 bits
            passive_lvl->head = passive->next_in_level;
            if (passive_lvl->head != 0xFFFFFFFFu) {
                order_nodes_[passive_lvl->head].prev_in_queue = 0xFFFFFFFFu;
            }
            if (passive_lvl->empty()) {
                passive_lvl->tail = 0xFFFFFFFFu;
                if (is_buy) {
                    clearLevelBitmap(ask_bitmap_, best_ask_idx_);
                    updateBestAsk();
                } else {
                    clearLevelBitmap(bid_bitmap_, best_bid_idx_);
                    updateBestBid();
                }
            }
            if constexpr (!std::is_null_pointer_v<std::decay_t<F>>)
                on_filled(passive);
        } else {
            passive->status = OrderStatus::PARTIAL;
        }
    }

    if (order->remaining == 0) order->status = OrderStatus::FILLED;
    return trades;
}
