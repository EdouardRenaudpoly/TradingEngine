#pragma once
#include "../book/order_types.hpp"
#include "../primitives/memory_pool.hpp"
#include "../primitives/spsc_queue.hpp"
#include "../primitives/latency.hpp"
#include "../book/price_ladder.hpp"
#include <atomic>
#include <cstring>
#include <cmath>
#include <iostream>
#include <iomanip>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>
#include <algorithm>

struct EngineStats {
    uint64_t orders_submitted  = 0;
    uint64_t orders_filled     = 0;
    uint64_t orders_rejected   = 0;
    uint64_t trades_total      = 0;
    uint64_t trades_with_mid   = 0;
    double   total_slippage    = 0.0;
    double   total_imbalance   = 0.0;
    double   total_queue_wait_ns = 0.0;

    double orderToTradeRatio() const noexcept {
        return trades_total > 0
            ? static_cast<double>(orders_submitted) / trades_total : 0.0;
    }
    double fillRate() const noexcept {
        return orders_submitted > 0
            ? static_cast<double>(orders_filled) / orders_submitted : 0.0;
    }
    double avgSlippage() const noexcept {
        return trades_with_mid > 0 ? total_slippage / trades_with_mid : 0.0;
    }
    double avgImbalance() const noexcept {
        return trades_total > 0 ? total_imbalance / trades_total : 0.0;
    }
    double avgQueueWaitNs() const noexcept {
        return orders_submitted > 0
            ? total_queue_wait_ns / orders_submitted : 0.0;
    }

    void print() const;
};

// Parameterised on pool and queue types so the lock-free and mutex variants share
// the same matching code.
template<typename PoolT, typename QueueT>
class MatchingEngineBase {
public:
    static constexpr std::size_t POOL_SIZE  = (1 << 16) - 1;
    static constexpr std::size_t QUEUE_SIZE = 1 << 12;

    MatchingEngineBase() = default;

    // Producer side. For ICEBERG, quantity is the total and peak_size the visible part.
    // Returns nullptr when the pool or the queue is full.
    Order* submit(uint64_t    trader_id,
                  const char* symbol,
                  double      price,
                  int32_t     quantity,
                  Side        side,
                  OrderType   type      = OrderType::LIMIT,
                  int32_t     peak_size = 0) noexcept;

    // While the matcher thread runs, do not call processAll() from another thread.
    void startMatcherThread();
    void stopMatcherThread();

    std::vector<Trade> processAll();

    PriceLadder::Snapshot bookSnapshot(const char* symbol);

    const LatencyTracker& latency()    const noexcept { return latency_; }
    const EngineStats&    stats()      const noexcept { return stats_; }
    uint64_t ordersProcessed()         const noexcept {
        return processed_.load(std::memory_order_relaxed);
    }

private:
    PoolT                          pool_;
    QueueT                         queue_;
    LatencyTracker                 latency_;
    EngineStats                    stats_;
    std::atomic<uint64_t>          processed_{0};
    double                         cpu_ghz_ = -1.0;

    std::jthread matcher_thread_;
    void matcherLoop(std::stop_token stop);

    std::unordered_map<uint64_t, std::unique_ptr<PriceLadder>> books_;

    static uint64_t symbolToKey(const char* s) noexcept {
        uint64_t key = 0;
        std::memcpy(&key, s, std::min(std::strlen(s), std::size_t(8)));
        return key;
    }

    struct IcebergState { int32_t peak_size; int32_t hidden_remaining; };
    std::unordered_map<uint64_t, IcebergState> icebergs_;

    PriceLadder&       getOrCreateBook(const char* symbol);
    std::vector<Trade> dispatchOrder(Order* order);
    void               annotateAndRecord(std::vector<Trade>& trades,
                                         const PriceLadder::Snapshot& snap_before);
};

template<typename P, typename Q>
void MatchingEngineBase<P,Q>::startMatcherThread() {
    matcher_thread_ = std::jthread([this](std::stop_token stop) {
        matcherLoop(stop);
    });
}

template<typename P, typename Q>
void MatchingEngineBase<P,Q>::stopMatcherThread() {
    matcher_thread_.request_stop();
    if (matcher_thread_.joinable())
        matcher_thread_.join();
}

template<typename P, typename Q>
void MatchingEngineBase<P,Q>::matcherLoop(std::stop_token stop) {
    while (!stop.stop_requested() || !queue_.empty()) {
        processAll();
        if (queue_.empty())
            std::this_thread::yield();
    }
}

template<typename P, typename Q>
PriceLadder& MatchingEngineBase<P,Q>::getOrCreateBook(const char* symbol) {
    auto& ptr = books_[symbolToKey(symbol)];
    if (!ptr) {
        ptr = std::make_unique<PriceLadder>(0.0, 500.0, 0.01, POOL_SIZE);
        ptr->setOrderStorage(pool_.storage_base());
    }
    return *ptr;
}

template<typename P, typename Q>
PriceLadder::Snapshot MatchingEngineBase<P,Q>::bookSnapshot(const char* symbol) {
    auto it = books_.find(symbolToKey(symbol));
    return it != books_.end() ? it->second->snapshot() : PriceLadder::Snapshot{};
}

template<typename P, typename Q>
Order* MatchingEngineBase<P,Q>::submit(uint64_t trader_id, const char* symbol,
                                        double price, int32_t quantity,
                                        Side side, OrderType type,
                                        int32_t peak_size) noexcept {
    Order* o = pool_.allocate();
    if (!o) return nullptr;

    Order* storage_base = pool_.storage_base();
    o->id           = static_cast<uint64_t>(o - storage_base);

    o->trader_id    = trader_id;
    o->price_cents  = static_cast<int32_t>(std::round(price * 100.0));
    o->quantity     = quantity;
    o->remaining    = (type == OrderType::ICEBERG && peak_size > 0)
                          ? std::min(peak_size, quantity)
                          : quantity;
    o->side         = side;
    o->type         = type;
    o->peak_size    = peak_size;
    o->status       = OrderStatus::NEW;
    o->timestamp_ns = rdtsc();
    o->next_in_level = 0xFFFFFFFFu;
    o->is_iceberg   = (type == OrderType::ICEBERG) ? 1 : 0;
    o->setSymbol(symbol);

    if (!queue_.push(o)) {
        pool_.deallocate(o);
        return nullptr;
    }

    stats_.orders_submitted++;
    return o;
}

template<typename P, typename Q>
std::vector<Trade> MatchingEngineBase<P,Q>::processAll() {
    if (cpu_ghz_ <= 0.0) cpu_ghz_ = estimateCpuGhz();

    std::vector<Trade> all;

    while (auto opt = queue_.pop()) {
        Order* o = *opt;

        uint64_t tsc_now     = rdtsc();
        uint64_t wait_cycles = tsc_now - o->timestamp_ns;
        stats_.total_queue_wait_ns += static_cast<double>(wait_cycles) / cpu_ghz_;

        uint64_t t0     = tsc_now;
        auto     trades = dispatchOrder(o);
        uint64_t t1     = rdtsc();

        latency_.record(t1 - t0);
        processed_.fetch_add(1, std::memory_order_relaxed);

        all.insert(all.end(), trades.begin(), trades.end());
    }
    return all;
}

template<typename P, typename Q>
void MatchingEngineBase<P,Q>::annotateAndRecord(std::vector<Trade>& trades,
                                                  const PriceLadder::Snapshot& snap) {
    int32_t mid_cents = snap.mid_cents();
    float   imb       = snap.imbalance();

    for (auto& t : trades) {
        t.mid_at_fill_cents  = mid_cents;
        t.book_imbalance     = imb;
        if (mid_cents > 0) {
            stats_.total_slippage += std::abs(t.price_cents - mid_cents) * t.quantity;
            stats_.trades_with_mid++;
        }
        stats_.total_imbalance += std::abs(imb);
        stats_.trades_total++;
    }
}

template<typename P, typename Q>
std::vector<Trade> MatchingEngineBase<P,Q>::dispatchOrder(Order* order) {
    PriceLadder& book = getOrCreateBook(order->symbol);
    Order* storage_base = pool_.storage_base();
    Side aggressive_side = order->side;

    std::vector<Order*> renewals;

    auto reclaim = [&, storage_base](Order* filled) {
        if (!filled->is_iceberg) {
            pool_.deallocate(filled);
            return;
        }

        auto it = icebergs_.find(filled->id);
        if (it != icebergs_.end()) {
            auto& state = it->second;
            if (state.hidden_remaining > 0) {
                int32_t tranche = std::min(state.peak_size, state.hidden_remaining);
                state.hidden_remaining -= tranche;

                Order* r = pool_.allocate();
                if (r) {
                    *r            = *filled;
                    r->id         = static_cast<uint64_t>(r - storage_base);
                    r->remaining  = tranche;
                    r->quantity   = tranche;
                    r->status     = OrderStatus::NEW;
                    r->next_in_level = 0xFFFFFFFFu;
                    r->timestamp_ns = rdtsc();

                    if (state.hidden_remaining > 0)
                        icebergs_[r->id] = {state.peak_size, state.hidden_remaining};

                    renewals.push_back(r);
                }
                icebergs_.erase(it);
                pool_.deallocate(filled);
                return;
            }
            icebergs_.erase(it);
        }
        pool_.deallocate(filled);
    };

    // MARKET orders carry no limit price; every other type must fit the book.
    if (order->type != OrderType::MARKET && !book.inRange(order->price_cents)) [[unlikely]] {
        order->status = OrderStatus::REJECTED;
        stats_.orders_rejected++;
        pool_.deallocate(order);
        return {};
    }

    // Taken before the order touches the book: trades are measured against this state.
    const auto snap_before = book.snapshot();
    std::vector<Trade> trades;

    switch (order->type) {
        case OrderType::LIMIT:
            book.insert(order);
            trades = book.match(order, reclaim);
            break;

        case OrderType::MARKET: {
            auto t = book.matchMarket(order, reclaim);
            trades.insert(trades.end(), t.begin(), t.end());

            while (order->remaining > 0 && !renewals.empty()) {
                std::vector<Order*> batch;
                std::swap(batch, renewals);
                for (Order* r : batch) book.insert(r);
                auto more = book.matchMarket(order, reclaim);
                trades.insert(trades.end(), more.begin(), more.end());
    }

            if (order->remaining > 0) order->status = OrderStatus::CANCELLED;
            pool_.deallocate(order);
            break;
    }

        case OrderType::IOC:
            book.insert(order);
            trades = book.match(order, reclaim);
            if (order->remaining > 0) book.cancel(order->id, reclaim);
            break;

        case OrderType::FOK:
            if (!book.canFill(order->side, order->price_cents, order->remaining)) [[unlikely]] {
                order->status = OrderStatus::REJECTED;
                stats_.orders_rejected++;
                pool_.deallocate(order);
                return {};
    }
            book.insert(order);
            trades = book.match(order, reclaim);
            break;

        case OrderType::POST_ONLY:
            if (book.canFill(order->side, order->price_cents, 1)) [[unlikely]] {
                order->status = OrderStatus::REJECTED;
                stats_.orders_rejected++;
                pool_.deallocate(order);
                return {};
    }
            book.insert(order);
            break;

        case OrderType::ICEBERG:
            if (order->peak_size > 0)
                icebergs_[order->id] = {
                    order->peak_size,
                    order->quantity - order->remaining
                };
            book.insert(order);
            trades = book.match(order, reclaim);
            break;
    }

    // Iceberg tranches created during matching are re-inserted until none remain.
    while (!renewals.empty()) {
        std::vector<Order*> batch;
        std::swap(batch, renewals);
        for (Order* r : batch) book.insert(r);
        auto more = book.matchWithSide(aggressive_side, reclaim);
        trades.insert(trades.end(), more.begin(), more.end());
    }

    if (!trades.empty()) {
        annotateAndRecord(trades, snap_before);
        stats_.orders_filled++;
    }

    return trades;
}

using MatchingEngine = MatchingEngineBase<
    MemoryPoolVersioned<Order, (1 << 16) - 1>,
    SPSCQueue<Order*, 1 << 12>
>;

extern template class MatchingEngineBase<
    MemoryPoolVersioned<Order, (1 << 16) - 1>,
    SPSCQueue<Order*, 1 << 12>
>;
