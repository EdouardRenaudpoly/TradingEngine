#include <gtest/gtest.h>
#include "engine/core/primitives/memory_pool_versioned.hpp"
#include "engine/core/primitives/latency.hpp"
#include "engine/core/book/order_types.hpp"
#include <vector>
#include <algorithm>

// Debug test: Capture exactly when/why the 3062ns spike occurs

TEST(PoolSpikeDebug, VersionedPool_CaptureSpike) {
    MemoryPoolVersioned<Order, 4096> pool;
    std::vector<uint64_t> all_latencies;
    std::vector<Order*> allocated;

    // Run same pattern as HeavyContention
    for (int iter = 0; iter < 20'000; ++iter) {
        if (iter % 2 == 0) {
            uint64_t t0 = rdtsc();
            Order* o = pool.allocate();
            uint64_t t1 = rdtsc();

            if (o) {
                uint64_t cycles = t1 - t0;
                all_latencies.push_back(cycles);
                allocated.push_back(o);

                // Print spike in real-time
                if (cycles > 2000) {
                    double ns = static_cast<double>(cycles) / 2.92;
                    printf("[SPIKE at iter=%d] allocate() took %.1f ns (%lu cycles)\n",
                           iter, ns, cycles);
                    printf("  Pool state: %zu allocated\n", allocated.size());

                    // Print the actual object
                    printf("  Returned Order* = %p, offset = %ld\n",
                           (void*)o, o - &pool.storage_[0]);
                }
            }
        } else if (!allocated.empty()) {
            uint64_t t0 = rdtsc();
            pool.deallocate(allocated.back());
            uint64_t t1 = rdtsc();

            uint64_t cycles = t1 - t0;
            allocated.pop_back();

            if (cycles > 1000) {
                double ns = static_cast<double>(cycles) / 2.92;
                printf("[SPIKE at iter=%d] deallocate() took %.1f ns (%lu cycles)\n",
                       iter, ns, cycles);
            }
        }
    }

    // Analysis
    std::sort(all_latencies.begin(), all_latencies.end());

    uint64_t p50_cycles = all_latencies[all_latencies.size() / 2];
    uint64_t p99_cycles = all_latencies[all_latencies.size() * 99 / 100];
    uint64_t max_cycles = all_latencies.back();

    printf("\n=== Latency Statistics (cycles) ===\n");
    printf("p50: %lu (%.1f ns)\n", p50_cycles, static_cast<double>(p50_cycles) / 2.92);
    printf("p99: %lu (%.1f ns)\n", p99_cycles, static_cast<double>(p99_cycles) / 2.92);
    printf("max: %lu (%.1f ns)\n", max_cycles, static_cast<double>(max_cycles) / 2.92);

    // Count spikes
    int spike_count = 0;
    for (auto cycles : all_latencies) {
        if (cycles > 2000) spike_count++;
    }
    printf("\nSpikes > 2000 cycles: %d / %zu (%.2f%%)\n",
           spike_count, all_latencies.size(),
           100.0 * spike_count / all_latencies.size());
}

// Try to reproduce spike with minimal setup
TEST(PoolSpikeDebug, Versioned_MinimalSpike) {
    MemoryPoolVersioned<Order, 4096> pool;

    printf("\n=== Minimal Reproduction Test ===\n");

    // Pre-allocate some to trigger initial cache state
    std::vector<Order*> initial;
    for (int i = 0; i < 100; ++i) {
        initial.push_back(pool.allocate());
    }
    for (auto o : initial) {
        pool.deallocate(o);
    }

    // Now try to trigger spike
    printf("Running 5000 alloc/dealloc cycles...\n");

    int spike_found = 0;
    for (int iter = 0; iter < 5000; ++iter) {
        Order* o1 = pool.allocate();
        Order* o2 = pool.allocate();

        uint64_t t0 = rdtsc();
        pool.deallocate(o1);
        pool.deallocate(o2);
        uint64_t t1 = rdtsc();

        uint64_t cycles = t1 - t0;
        if (cycles > 2000) {
            spike_found++;
            if (spike_found <= 5) {  // Print first 5 spikes
                double ns = static_cast<double>(cycles) / 2.92;
                printf("  [%d] Spike found at iter=%d: %.1f ns\n",
                       spike_found, iter, ns);
            }
        }
    }

    printf("Total spikes found: %d / 5000 (%.2f%%)\n",
           spike_found, 100.0 * spike_found / 5000);
}
