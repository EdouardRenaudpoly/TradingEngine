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
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <errno.h>

// System-level metrics (engine-wide, not per-trader)
struct EngineStats {
    uint64_t orders_submitted  = 0;
    uint64_t orders_filled     = 0; // had ≥ 1 fill
    uint64_t orders_rejected   = 0;
    uint64_t trades_total      = 0;
    double   total_slippage    = 0.0; // sum |exec - mid_at_fill| * qty
    double   total_imbalance   = 0.0; // sum of |imbalance| at each trade
    double   total_queue_wait_ns = 0.0; // sum of submission→dispatch wait

    // Derived metrics
    double orderToTradeRatio() const noexcept {
        return trades_total > 0
            ? static_cast<double>(orders_submitted) / trades_total : 0.0;
    }
    double fillRate() const noexcept {
        return orders_submitted > 0
            ? static_cast<double>(orders_filled) / orders_submitted : 0.0;
    }
    double avgSlippage() const noexcept {
        return trades_total > 0 ? total_slippage / trades_total : 0.0;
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

// MatchingEngineBase is parameterised on its pool and queue types so the
// lock-free and mutex variants share one implementation.
// Use the MatchingEngine / MatchingEngineMutex aliases — do not instantiate directly.
template<typename PoolT, typename QueueT>
class MatchingEngineBase {
public:
    static constexpr std::size_t POOL_SIZE  = (1 << 16) - 1; // 65535 pre-allocated orders (must be < 65536 for 16-bit indexing)
    static constexpr std::size_t QUEUE_SIZE = 1 << 12; // 4 096 slots

    MatchingEngineBase() = default;
    // jthread joins automatically on destruction — no manual destructor needed.

    // Producer thread — allocate from pool, push to queue.
    // For ICEBERG: set peak_size > 0 and quantity = total (hidden + first tranche).
    Order* submit(uint64_t    trader_id,
                  const char* symbol,
                  double      price,
                  int32_t     quantity,
                  Side        side,
                  OrderType   type      = OrderType::LIMIT,
                  int32_t     peak_size = 0) noexcept;

    // Two-thread mode: start a dedicated consumer thread that drains and matches
    // continuously. While it is running, do NOT call processAll() from another thread.
    void startMatcherThread();
    // Signal the consumer thread to stop and block until it drains the queue and exits.
    void stopMatcherThread();

    // Single-thread mode — drain queue, match, record all metrics.
    std::vector<Trade> processAll();

    // Setup real-time threading for ultra-low latency (requires root/CAP_SYS_NICE)
    // CPU affinity, SCHED_FIFO, and memory locking for predictable sub-microsecond latency
    static void setupRealTimeThreading(int cpu_affinity = -1) noexcept;

    // Read current book state (e.g. to capture mid-price before submitting)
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
    std::atomic<uint32_t>          next_slot_{0};      // Slot counter (0..POOL_SIZE-1)
    std::atomic<uint32_t>          generation_{0};     // Incremented when slot counter wraps
    std::atomic<uint64_t>          processed_{0};
    double                         cpu_ghz_ = -1.0; // calibrated lazily

    // jthread carries its own stop_source; no manual stop_flag_ needed.
    // On destruction it calls request_stop() + join() automatically.
    std::jthread matcher_thread_;
    void matcherLoop(std::stop_token stop);

    // Symbol stored as uint64_t (8 bytes reinterpreted): integer hash is one CPU
    // instruction vs strlen + iterative hash for std::string.
    std::unordered_map<uint64_t, std::unique_ptr<PriceLadder>> books_;

    static uint64_t symbolToKey(const char* s) noexcept {
        uint64_t key = 0;
        std::memcpy(&key, s, std::min(std::strlen(s), std::size_t(8)));
        return key;
    }

    // ICEBERG state: hidden quantity remaining after current visible tranche
    struct IcebergState { int32_t peak_size; int32_t hidden_remaining; };
    std::unordered_map<uint64_t, IcebergState> icebergs_; // keyed by order id

    PriceLadder&       getOrCreateBook(const char* symbol);
    std::vector<Trade> dispatchOrder(Order* order);
    void               annotateAndRecord(std::vector<Trade>& trades,
                                         const PriceLadder::Snapshot& snap_before);
};

// ── Template method bodies ──────────────────────────────────────────────────────
// Defined here so all explicit instantiation TUs can see them.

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
void MatchingEngineBase<P,Q>::setupRealTimeThreading(int cpu_affinity) noexcept {
    // 1. CPU Affinity (pin to specific CPU)
    if (cpu_affinity >= 0) {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(cpu_affinity, &cpuset);
        if (pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset) != 0) {
            std::cerr << "[warn] Failed to set CPU affinity to CPU " << cpu_affinity
                      << " (need root?)\n";
        } else {
            std::cerr << "[info] CPU affinity set to CPU " << cpu_affinity << "\n";
        }
    }

    // 2. Real-time scheduling (SCHED_FIFO highest priority)
    struct sched_param param;
    param.sched_priority = sched_get_priority_max(SCHED_FIFO) - 1;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) != 0) {
        std::cerr << "[warn] Failed to set SCHED_FIFO priority (need root?)\n";
    } else {
        std::cerr << "[info] Real-time scheduling enabled (SCHED_FIFO, priority="
                  << param.sched_priority << ")\n";
    }

    // 3. Lock memory pages (prevent page faults) - optional, may require extra RAM
    // Commented out to avoid bad_alloc; uncomment if system has sufficient free RAM
    // if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
    //     std::cerr << "[warn] Failed to lock memory (mlockall)\n";
    // } else {
    //     std::cerr << "[info] Memory locked (mlockall)\n";
    // }

    // 4. Increase file descriptor limit
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        rl.rlim_cur = rl.rlim_max;
        if (setrlimit(RLIMIT_NOFILE, &rl) == 0) {
            std::cerr << "[info] File descriptor limit set to " << rl.rlim_max << "\n";
        }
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

    // Encode order ID as: (generation << 16) | actual_pool_index
    // actual_pool_index = o - storage_base is unique among live orders, prevents collisions
    Order* storage_base = pool_.storage_base();
    uint32_t actual_idx = static_cast<uint32_t>(o - storage_base);
    uint32_t gen = generation_.load(std::memory_order_acquire);
    o->id           = (static_cast<uint64_t>(gen) << 16) | actual_idx;

    o->trader_id    = trader_id;
    o->price_cents  = static_cast<int32_t>(std::round(price * 100.0));  // Convert double price to cents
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
        stats_.total_slippage  += std::abs(t.price_cents - mid_cents) * t.quantity;
        stats_.total_imbalance += std::abs(imb);
        stats_.trades_total++;
    }
}

template<typename P, typename Q>
std::vector<Trade> MatchingEngineBase<P,Q>::dispatchOrder(Order* order) {
    PriceLadder& book = getOrCreateBook(order->symbol);
    Order* storage_base = pool_.storage_base();  // Get storage base for ID generation
    Side aggressive_side = order->side;  // Capture side before order may be deallocated

    // Lazy snapshot: only compute if we have trades (88% non-matching orders skip this)
    // PriceLadder::Snapshot snap_before;  // Will compute if needed after matching

    std::vector<Order*> renewals; // iceberg tranches to re-insert after each match cycle

    auto reclaim = [&, storage_base](Order* filled) {  // Capture storage_base
        // Fast path: skip hash lookup for non-iceberg orders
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
                    // ID uses actual pool index (not modulo) to avoid collisions
                    // Format: (generation << 16) | actual_pool_index
                    uint32_t actual_idx = static_cast<uint32_t>(r - storage_base);  // Index from pointer arithmetic
                    uint32_t gen = generation_.load(std::memory_order_acquire);  // Read generation safely
                    r->id         = (static_cast<uint64_t>(gen) << 16) | actual_idx;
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

    std::vector<Trade> trades;

    // Capture aggressive order side before it may be deallocated (before switch that may deallocate order)
    {
        Side aggressive_side = order->side;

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
                order->quantity - order->remaining // hidden = total - first tranche
            };
        book.insert(order);
        trades = book.match(order, reclaim);
        break;
    }

        // Renewal loop: use captured aggressive_side, not original order pointer (may be deallocated)
        while (!renewals.empty()) {
            std::vector<Order*> batch;
            std::swap(batch, renewals);
            for (Order* r : batch) book.insert(r);
            auto more = book.matchWithSide(aggressive_side, reclaim);
            trades.insert(trades.end(), more.begin(), more.end());
        }
    }  // End of block containing aggressive_side

    // Lazy snapshot: only compute if we have trades (saves 100-200ns on non-matching orders)
    if (!trades.empty()) {
        auto snap_before = book.snapshot();
        annotateAndRecord(trades, snap_before);
        stats_.orders_filled++;
    }

    return trades;
}

// ── Aliases ────────────────────────────────────────────────────────────────────

// Lock-free engine (default) — Versioned pool + acquire/release SPSC queue.
using MatchingEngine = MatchingEngineBase<
    MemoryPoolVersioned<Order, (1 << 16) - 1>,
    SPSCQueue<Order*, 1 << 12>
>;

// Suppress re-instantiation in every TU that includes this header.
// The definition lives in matching_engine.cpp.
extern template class MatchingEngineBase<
    MemoryPoolVersioned<Order, (1 << 16) - 1>,
    SPSCQueue<Order*, 1 << 12>
>;
