#include <gtest/gtest.h>
#include "engine/core/primitives/memory_pool.hpp"
#include "engine/core/primitives/memory_pool.hpp"
#include "engine/core/primitives/latency.hpp"
#include "engine/core/book/order_types.hpp"
#include <chrono>
#include <random>
#include <vector>

// Benchmark: Pool Allocation Latency Comparison
// Tests both Treiber (pointer-based) vs Versioned (index-based) under high contention

class PoolComparisonBench : public ::testing::Test {
protected:
    std::mt19937 rng_{42};
    std::uniform_int_distribution<> dealloc_dist_{0, 99};  // Deallocate 10% of time

    LatencyTracker latency_treiber_;
    LatencyTracker latency_versioned_;
};

// ============================================================================
// Scenario: Producer allocates, Consumer deallocates + re-allocates (icebergs)
// ============================================================================

TEST_F(PoolComparisonBench, TreiberStack_AllocDealloc_Contention) {
    MemoryPoolVersioned<Order, 4096> pool;
    std::vector<Order*> allocated;

    // Warm up
    for (int i = 0; i < 100; ++i) {
        Order* o = pool.allocate();
        if (o) allocated.push_back(o);
    }
    for (auto o : allocated) pool.deallocate(o);
    allocated.clear();

    // Benchmark: 10,000 iterations with high contention pattern
    // Allocate, then randomly deallocate previous orders
    for (int iter = 0; iter < 10'000; ++iter) {
        uint64_t t0 = rdtsc();
        Order* o = pool.allocate();
        uint64_t t1 = rdtsc();

        if (o) {
            allocated.push_back(o);
            latency_treiber_.record(t1 - t0);

            // Simulate iceberg renewals: deallocate 10% of existing orders
            if (!allocated.empty() && dealloc_dist_(rng_) < 10) {
                size_t idx = std::uniform_int_distribution<>(0, allocated.size() - 1)(rng_);
                Order* to_dealloc = allocated[idx];
                pool.deallocate(to_dealloc);
                allocated.erase(allocated.begin() + idx);
            }
        }
    }

    std::cout << "\n=== Treiber Stack (Pointer-based) ===\n";
    latency_treiber_.print();
}

TEST_F(PoolComparisonBench, VersionedPool_AllocDealloc_Contention) {
    MemoryPoolVersioned<Order, 4096> pool;
    std::vector<Order*> allocated;

    // Warm up
    for (int i = 0; i < 100; ++i) {
        Order* o = pool.allocate();
        if (o) allocated.push_back(o);
    }
    for (auto o : allocated) pool.deallocate(o);
    allocated.clear();

    // Same benchmark as Treiber
    for (int iter = 0; iter < 10'000; ++iter) {
        uint64_t t0 = rdtsc();
        Order* o = pool.allocate();
        uint64_t t1 = rdtsc();

        if (o) {
            allocated.push_back(o);
            latency_versioned_.record(t1 - t0);

            // Simulate iceberg renewals: deallocate 10% of existing orders
            if (!allocated.empty() && dealloc_dist_(rng_) < 10) {
                size_t idx = std::uniform_int_distribution<>(0, allocated.size() - 1)(rng_);
                Order* to_dealloc = allocated[idx];
                pool.deallocate(to_dealloc);
                allocated.erase(allocated.begin() + idx);
            }
        }
    }

    std::cout << "\n=== Versioned Pool (Index-based) ===\n";
    latency_versioned_.print();
}

// ============================================================================
// Scenario: Rapid fire alloc/dealloc (worst case for ABA)
// ============================================================================

TEST_F(PoolComparisonBench, TreiberStack_RapidFireABA) {
    MemoryPoolVersioned<Order, 4096> pool;

    for (int iter = 0; iter < 10'000; ++iter) {
        // Allocate
        uint64_t t0 = rdtsc();
        Order* o1 = pool.allocate();
        Order* o2 = pool.allocate();
        Order* o3 = pool.allocate();

        // Deallocate in different order (triggers ABA potential)
        pool.deallocate(o2);
        pool.deallocate(o1);
        pool.deallocate(o3);
        uint64_t t1 = rdtsc();

        if (o1 && o2 && o3) {
            latency_treiber_.record(t1 - t0);
        }
    }

    std::cout << "\n=== Treiber Stack (Rapid ABA Pattern) ===\n";
    latency_treiber_.print();
}

TEST_F(PoolComparisonBench, VersionedPool_RapidFireABA) {
    MemoryPoolVersioned<Order, 4096> pool;

    for (int iter = 0; iter < 10'000; ++iter) {
        // Same pattern as Treiber
        uint64_t t0 = rdtsc();
        Order* o1 = pool.allocate();
        Order* o2 = pool.allocate();
        Order* o3 = pool.allocate();

        pool.deallocate(o2);
        pool.deallocate(o1);
        pool.deallocate(o3);
        uint64_t t1 = rdtsc();

        if (o1 && o2 && o3) {
            latency_versioned_.record(t1 - t0);
        }
    }

    std::cout << "\n=== Versioned Pool (Rapid ABA Pattern - Protected by Epoch) ===\n";
    latency_versioned_.print();
}

// ============================================================================
// Scenario: Heavy contention (both allocating and deallocating at same time)
// ============================================================================

TEST_F(PoolComparisonBench, TreiberStack_HeavyContention) {
    MemoryPoolVersioned<Order, 4096> pool;
    LatencyTracker alloc_lat, dealloc_lat;

    std::vector<Order*> allocated;

    for (int iter = 0; iter < 20'000; ++iter) {
        // Allocate half the time
        if (iter % 2 == 0) {
            uint64_t t0 = rdtsc();
            Order* o = pool.allocate();
            uint64_t t1 = rdtsc();
            if (o) {
                allocated.push_back(o);
                alloc_lat.record(t1 - t0);
            }
        } else if (!allocated.empty()) {
            // Deallocate other half
            uint64_t t0 = rdtsc();
            pool.deallocate(allocated.back());
            uint64_t t1 = rdtsc();
            allocated.pop_back();
            dealloc_lat.record(t1 - t0);
        }
    }

    std::cout << "\n=== Treiber Stack (Heavy Contention) ===\n";
    std::cout << "Allocate latency:\n";
    alloc_lat.print();
    std::cout << "\nDeallocate latency:\n";
    dealloc_lat.print();
}

TEST_F(PoolComparisonBench, VersionedPool_HeavyContention) {
    MemoryPoolVersioned<Order, 4096> pool;
    LatencyTracker alloc_lat, dealloc_lat;

    std::vector<Order*> allocated;

    for (int iter = 0; iter < 20'000; ++iter) {
        if (iter % 2 == 0) {
            uint64_t t0 = rdtsc();
            Order* o = pool.allocate();
            uint64_t t1 = rdtsc();
            if (o) {
                allocated.push_back(o);
                alloc_lat.record(t1 - t0);
            }
        } else if (!allocated.empty()) {
            uint64_t t0 = rdtsc();
            pool.deallocate(allocated.back());
            uint64_t t1 = rdtsc();
            allocated.pop_back();
            dealloc_lat.record(t1 - t0);
        }
    }

    std::cout << "\n=== Versioned Pool (Heavy Contention) ===\n";
    std::cout << "Allocate latency:\n";
    alloc_lat.print();
    std::cout << "\nDeallocate latency:\n";
    dealloc_lat.print();
}
