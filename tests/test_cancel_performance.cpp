#include <gtest/gtest.h>
#include "../engine/core/book/price_ladder.hpp"
#include "../engine/core/primitives/memory_pool.hpp"
#include <chrono>
#include <vector>
#include <random>
#include <iomanip>
#include <cmath>

// Benchmark results for both rdtsc and steady_clock
struct BenchmarkResults {
    struct Stats {
        uint64_t min_val, max_val, mean, median, p95, p99;
    };
    Stats rdtsc_cycles;
    Stats rdtsc_ns;
    Stats clock_ns;
};

// Measure steady_clock overhead once at startup
static uint64_t measure_steady_overhead() {
    std::vector<uint64_t> overheads;
    for (int i = 0; i < 10000; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        auto t1 = std::chrono::steady_clock::now();
        overheads.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }
    std::sort(overheads.begin(), overheads.end());
    return overheads[overheads.size() / 2];
}

static const uint64_t STEADY_CLOCK_OVERHEAD_NS = measure_steady_overhead();

class CancelPerformanceTest : public ::testing::Test {
protected:
    static constexpr std::size_t POOL_SIZE = 65535;
    MemoryPoolVersioned<Order, POOL_SIZE> pool_;
    PriceLadder book_{0.0, 500.0, 0.01, POOL_SIZE};
    std::vector<Order*> orders_;
    std::mt19937 rng_{42};

    void SetUp() override {
        book_.setOrderStorage(pool_.storage_base());
    }

    Order* submitOrder(uint64_t trader_id, double price, int32_t qty, Side side) {
        Order* o = pool_.allocate();
        if (!o) return nullptr;

        static uint64_t next_id = 1;
        o->id = next_id++;
        o->trader_id = trader_id;
        o->price_cents = static_cast<int32_t>(std::round(price * 100.0));
        o->quantity = qty;
        o->remaining = qty;
        o->side = side;
        o->type = OrderType::LIMIT;
        o->status = OrderStatus::NEW;
        o->timestamp_ns = 0;
        o->next_in_level = 0xFFFFFFFFu;
        o->setSymbol("TEST");

        if (book_.insert(o)) {
            orders_.push_back(o);
            return o;
        }
        pool_.deallocate(o);
        return nullptr;
    }

    void TearDown() override {
        for (auto* o : orders_) {
            if (o->status != OrderStatus::CANCELLED && o->status != OrderStatus::FILLED) {
                pool_.deallocate(o);
            }
        }
        orders_.clear();
    }
};

// Test 1: Correctness - simple cancel
TEST_F(CancelPerformanceTest, SimpleCancelCorrectness) {
    Order* o1 = submitOrder(1, 100.0, 100, Side::BUY);
    Order* o2 = submitOrder(2, 100.0, 200, Side::BUY);
    Order* o3 = submitOrder(3, 100.0, 300, Side::BUY);

    ASSERT_NE(o1, nullptr);
    ASSERT_NE(o2, nullptr);
    ASSERT_NE(o3, nullptr);
    EXPECT_EQ(o1->status, OrderStatus::NEW);
    EXPECT_EQ(o2->status, OrderStatus::NEW);
    EXPECT_EQ(o3->status, OrderStatus::NEW);

    // Cancel middle order
    bool cancelled = book_.cancel(o2->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(o2->status, OrderStatus::CANCELLED);

    // Verify o1 and o3 still exist
    EXPECT_EQ(o1->status, OrderStatus::NEW);
    EXPECT_EQ(o3->status, OrderStatus::NEW);

    // Try to cancel already-cancelled order
    bool re_cancelled = book_.cancel(o2->id);
    EXPECT_FALSE(re_cancelled);
}

// Test 2: Correctness - cancel head
TEST_F(CancelPerformanceTest, CancelHead) {
    Order* o1 = submitOrder(1, 100.0, 100, Side::BUY);
    Order* o2 = submitOrder(2, 100.0, 200, Side::BUY);

    bool cancelled = book_.cancel(o1->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(o1->status, OrderStatus::CANCELLED);
    EXPECT_EQ(o2->status, OrderStatus::NEW);
}

// Test 3: Correctness - cancel tail
TEST_F(CancelPerformanceTest, CancelTail) {
    Order* o1 = submitOrder(1, 100.0, 100, Side::BUY);
    Order* o2 = submitOrder(2, 100.0, 200, Side::BUY);

    bool cancelled = book_.cancel(o2->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(o1->status, OrderStatus::NEW);
    EXPECT_EQ(o2->status, OrderStatus::CANCELLED);
}

// Test 4: Correctness - cancel from long queue
TEST_F(CancelPerformanceTest, CancelFromLongQueue) {
    std::vector<Order*> queue_orders;
    for (int i = 0; i < 1000; ++i) {
        Order* o = submitOrder(i % 100, 150.0, 100, Side::BUY);
        queue_orders.push_back(o);
    }

    // Cancel middle order
    Order* target = queue_orders[500];
    bool cancelled = book_.cancel(target->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(target->status, OrderStatus::CANCELLED);

    // Verify neighbors
    EXPECT_EQ(queue_orders[499]->status, OrderStatus::NEW);
    EXPECT_EQ(queue_orders[501]->status, OrderStatus::NEW);
}

// Test 5: Performance - cancel latency benchmark (rdtsc vs steady_clock)
TEST_F(CancelPerformanceTest, CancelLatencyBenchmark) {
    std::vector<Order*> queue;
    for (int i = 0; i < 10000; ++i) {
        Order* o = submitOrder(i % 100, 150.0, 100, Side::BUY);
        queue.push_back(o);
    }

    std::vector<uint64_t> latencies;
    std::uniform_int_distribution<> idx_dist(0, queue.size() - 1);

    // Measure cancel latencies using steady_clock
    for (int i = 0; i < 1000; ++i) {
        int cancel_idx = idx_dist(rng_);
        Order* target = queue[cancel_idx];
        if (target->status == OrderStatus::CANCELLED) continue;

        auto t0 = std::chrono::steady_clock::now();
        book_.cancel(target->id);
        auto t1 = std::chrono::steady_clock::now();
        latencies.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }

    std::sort(latencies.begin(), latencies.end());

    auto calc = [](const std::vector<uint64_t>& v) {
        uint64_t sum = 0;
        for (auto x : v) sum += x;
        return std::make_tuple(v.front(), v.back(), v[v.size()/2], v[v.size()*95/100], v[v.size()*99/100], sum/v.size());
    };

    auto [lat_min, lat_max, lat_med, lat_p95, lat_p99, lat_mean] = calc(latencies);

    auto subtract_overhead = [](int64_t value, int64_t overhead) {
        return std::max(0L, value - overhead);
    };

    std::cout << "\n=== Cancel Latency (steady_clock, overhead-corrected) ===\n";
    std::cout << "Clock overhead: " << STEADY_CLOCK_OVERHEAD_NS << " ns\n\n";

    std::cout << "Raw measurements:\n";
    std::cout << "  min    : " << lat_min << " ns\n";
    std::cout << "  mean   : " << lat_mean << " ns\n";
    std::cout << "  median : " << lat_med << " ns\n";
    std::cout << "  p95    : " << lat_p95 << " ns\n";
    std::cout << "  p99    : " << lat_p99 << " ns\n";
    std::cout << "  max    : " << lat_max << " ns\n";

    uint64_t corrected_min = subtract_overhead(lat_min, STEADY_CLOCK_OVERHEAD_NS);
    uint64_t corrected_mean = subtract_overhead(lat_mean, STEADY_CLOCK_OVERHEAD_NS);
    uint64_t corrected_med = subtract_overhead(lat_med, STEADY_CLOCK_OVERHEAD_NS);
    uint64_t corrected_p95 = subtract_overhead(lat_p95, STEADY_CLOCK_OVERHEAD_NS);
    uint64_t corrected_p99 = subtract_overhead(lat_p99, STEADY_CLOCK_OVERHEAD_NS);

    std::cout << "\nCorrected (overhead subtracted):\n";
    std::cout << "  min    : " << corrected_min << " ns\n";
    std::cout << "  mean   : " << corrected_mean << " ns\n";
    std::cout << "  median : " << corrected_med << " ns\n";
    std::cout << "  p95    : " << corrected_p95 << " ns\n";
    std::cout << "  p99    : " << corrected_p99 << " ns\n";

    EXPECT_LT(lat_p99, lat_med * 10);
}

// Test 6: Stress test - many random cancels
TEST_F(CancelPerformanceTest, RandomCancelStress) {
    // Create many orders across multiple price levels
    std::vector<Order*> all_orders;
    std::vector<std::vector<Order*>> price_levels;

    for (int price_level = 100; price_level <= 110; ++price_level) {
        std::vector<Order*> level;
        for (int i = 0; i < 100; ++i) {
            Order* o = submitOrder(i % 50, price_level * 1.0, 100, Side::BUY);
            level.push_back(o);
            all_orders.push_back(o);
        }
        price_levels.push_back(level);
    }

    std::uniform_int_distribution<> price_dist(0, price_levels.size() - 1);
    std::uniform_int_distribution<> order_dist(0, 99);

    // Random cancels
    int successful = 0, failed = 0;
    for (int i = 0; i < 500; ++i) {
        int p_idx = price_dist(rng_);
        int o_idx = order_dist(rng_);
        Order* target = price_levels[p_idx][o_idx];

        if (target->status == OrderStatus::NEW) {
            bool cancelled = book_.cancel(target->id);
            EXPECT_TRUE(cancelled);
            successful++;
        } else {
            bool should_fail = book_.cancel(target->id);
            EXPECT_FALSE(should_fail);
            failed++;
        }
    }

    std::cout << "\n=== Random Cancel Stress Test ===\n";
    std::cout << "  Successful cancels: " << successful << "\n";
    std::cout << "  Failed cancels (already done): " << failed << "\n";
}

// Test 7: Performance comparison with matching
TEST_F(CancelPerformanceTest, CancelVsMatchingLatency) {
    // Create orders
    std::vector<Order*> buy_orders, sell_orders;
    for (int i = 0; i < 1000; ++i) {
        Order* b = submitOrder(i % 100, 150.0, 100, Side::BUY);
        Order* s = submitOrder(i % 100 + 100, 151.0, 100, Side::SELL);
        buy_orders.push_back(b);
        sell_orders.push_back(s);
    }

    std::vector<uint64_t> cancel_lats, match_lats;

    // Measure cancel latency
    for (int i = 0; i < 500; ++i) {
        if (i < buy_orders.size() && buy_orders[i]->status == OrderStatus::NEW) {
            auto t0 = std::chrono::high_resolution_clock::now();
            book_.cancel(buy_orders[i]->id);
            auto t1 = std::chrono::high_resolution_clock::now();
            cancel_lats.push_back(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            );
        }
    }

    // Measure match latency
    for (int i = 0; i < 500; ++i) {
        if (i < sell_orders.size() && sell_orders[i]->status == OrderStatus::NEW) {
            auto t0 = std::chrono::high_resolution_clock::now();
            auto trades = book_.match();
            auto t1 = std::chrono::high_resolution_clock::now();
            match_lats.push_back(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            );
        }
    }

    auto subtract_overhead = [](int64_t value, int64_t overhead) {
        return std::max(0L, value - overhead);
    };

    if (!cancel_lats.empty()) {
        std::sort(cancel_lats.begin(), cancel_lats.end());
        uint64_t cancel_median = cancel_lats[cancel_lats.size() / 2];
        uint64_t cancel_corrected = subtract_overhead(cancel_median, STEADY_CLOCK_OVERHEAD_NS);
        std::cout << "\n=== Cancel vs Matching Latency ===\n";
        std::cout << "  Cancel median: " << cancel_median << " ns (raw) → " << cancel_corrected << " ns (corrected)\n";
    }

    if (!match_lats.empty()) {
        std::sort(match_lats.begin(), match_lats.end());
        uint64_t match_median = match_lats[match_lats.size() / 2];
        uint64_t match_corrected = subtract_overhead(match_median, STEADY_CLOCK_OVERHEAD_NS);
        std::cout << "  Matching median: " << match_median << " ns (raw) → " << match_corrected << " ns (corrected)\n";
    }
}
