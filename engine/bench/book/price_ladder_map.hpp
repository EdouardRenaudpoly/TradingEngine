#pragma once
#include "../../core/book/order_types.hpp"
#include <map>
#include <vector>
#include <cstring>
#include <type_traits>
#include <unordered_map>

// std::map-based order book — same public interface as PriceLadder.
// Exists solely for the --benchmark-compare-book benchmark.
// Each price level is a red-black tree node: O(log n) lookup, pointer-chased
// traversal, heap-allocated nodes — the naive approach replaced by PriceLadder.
class PriceLadderMap {
public:
    struct Snapshot {
        double  best_bid  = 0.0;
        double  best_ask  = 0.0;
        int32_t bid_depth = 0;
        int32_t ask_depth = 0;
        double spread()    const noexcept { return best_ask - best_bid; }
        double mid()       const noexcept { return (best_bid + best_ask) / 2.0; }
        float  imbalance() const noexcept {
            int32_t total = bid_depth + ask_depth;
            return total > 0 ? static_cast<float>(bid_depth - ask_depth) / total : 0.0f;
        }
    };

    explicit PriceLadderMap(double min_price = 0.0, double max_price = 500.0,
                             double tick = 0.01, std::size_t max_orders = 65536);

    void setOrderStorage(Order* storage) noexcept { order_storage_ = storage; }

    void   insert(Order* order);
    template<typename F = std::nullptr_t>
    bool   cancel(uint64_t order_id, F reclaim = nullptr);
    bool   canFill(Side side, double price, int32_t qty) const noexcept;

    template<typename F = std::nullptr_t>
    std::vector<Trade> match(F on_filled = nullptr);

    template<typename F = std::nullptr_t>
    std::vector<Trade> matchMarket(Order* aggressor, F on_filled = nullptr);

    Snapshot snapshot() const noexcept;

private:
    struct Level {
        uint32_t head = 0xFFFFFFFFu;
        uint32_t tail = 0xFFFFFFFFu;
        int32_t depth = 0;
    };

    Order* order_storage_ = nullptr;
    uint32_t order_to_idx(Order* o) const noexcept { return static_cast<uint32_t>(o - order_storage_); }
    Order* idx_to_order(uint32_t idx) const noexcept { return &order_storage_[idx]; }

    // bids: highest price first (descending), asks: lowest price first (ascending)
    std::map<double, Level, std::greater<double>> bids_;
    std::map<double, Level>                       asks_;

    std::unordered_map<uint64_t, double> order_price_; // order_id → price for cancel

    void pushLevel(Level& lv, Order* o);
    Order* popLevel(Level& lv);
};
