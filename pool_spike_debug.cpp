#include "engine/core/primitives/memory_pool_versioned.hpp"
#include "engine/core/primitives/latency.hpp"
#include "engine/core/book/order_types.hpp"
#include <vector>
#include <algorithm>
#include <cstdio>

int main() {
    printf("=== Versioned Pool Spike Debug ===\n\n");

    MemoryPoolVersioned<Order, 4096> pool;
    std::vector<uint64_t> all_latencies;
    std::vector<Order*> allocated;

    int spike_count = 0;
    int iter_of_max_spike = -1;
    uint64_t max_spike = 0;

    // Run same pattern as HeavyContention test
    printf("Running 20,000 iterations (allocate/deallocate 50/50)...\n\n");

    for (int iter = 0; iter < 20'000; ++iter) {
        if (iter % 2 == 0) {
            // Allocate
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
                    printf("[SPIKE #%d at iter=%d] allocate() = %.1f ns (%lu cycles)\n",
                           ++spike_count, iter, ns, cycles);
                    printf("  Pool depth: %zu orders allocated\n", allocated.size());

                    if (cycles > max_spike) {
                        max_spike = cycles;
                        iter_of_max_spike = iter;
                    }
                }
            }
        } else if (!allocated.empty()) {
            // Deallocate
            uint64_t t0 = rdtsc();
            pool.deallocate(allocated.back());
            uint64_t t1 = rdtsc();

            uint64_t cycles = t1 - t0;
            allocated.pop_back();
            all_latencies.push_back(cycles);

            if (cycles > 1000) {
                double ns = static_cast<double>(cycles) / 2.92;
                printf("[SPIKE #%d at iter=%d] deallocate() = %.1f ns (%lu cycles)\n",
                       ++spike_count, iter, ns, cycles);

                if (cycles > max_spike) {
                    max_spike = cycles;
                    iter_of_max_spike = iter;
                }
            }
        }

        if ((iter + 1) % 5000 == 0) {
            printf("  Progress: %d/%d iterations\n", iter + 1, 20000);
        }
    }

    // Analysis
    std::sort(all_latencies.begin(), all_latencies.end());

    uint64_t p50_cycles = all_latencies[all_latencies.size() / 2];
    uint64_t p99_cycles = all_latencies[all_latencies.size() * 99 / 100];
    uint64_t max_cycles = all_latencies.back();

    printf("\n=== Latency Statistics (Versioned Pool) ===\n");
    printf("p50: %lu cycles = %.1f ns\n", p50_cycles, static_cast<double>(p50_cycles) / 2.92);
    printf("p95: %lu cycles = %.1f ns\n",
           all_latencies[all_latencies.size() * 95 / 100],
           static_cast<double>(all_latencies[all_latencies.size() * 95 / 100]) / 2.92);
    printf("p99: %lu cycles = %.1f ns\n", p99_cycles, static_cast<double>(p99_cycles) / 2.92);
    printf("max: %lu cycles = %.1f ns (at iter %d)\n",
           max_cycles, static_cast<double>(max_cycles) / 2.92, iter_of_max_spike);

    printf("\n=== Spike Analysis ===\n");
    printf("Total latency measurements: %zu\n", all_latencies.size());

    int count_1000 = 0, count_2000 = 0, count_3000 = 0;
    for (auto cycles : all_latencies) {
        if (cycles > 1000) count_1000++;
        if (cycles > 2000) count_2000++;
        if (cycles > 3000) count_3000++;
    }

    printf("Measurements > 1000 cycles: %d (%.2f%%)\n", count_1000, 100.0 * count_1000 / all_latencies.size());
    printf("Measurements > 2000 cycles: %d (%.2f%%)\n", count_2000, 100.0 * count_2000 / all_latencies.size());
    printf("Measurements > 3000 cycles: %d (%.2f%%)\n", count_3000, 100.0 * count_3000 / all_latencies.size());

    printf("\n=== Interpretation ===\n");
    if (count_3000 <= 1) {
        printf("✓ Max spike (%.1f ns) is likely SYSTEM NOISE\n",
               static_cast<double>(max_cycles) / 2.92);
        printf("  - Occurs at iteration %d (random?)\n", iter_of_max_spike);
        printf("  - p99 is only %.1f ns (normal)\n", static_cast<double>(p99_cycles) / 2.92);
        printf("  - Probably: context switch, page fault, or timer interrupt\n");
    } else {
        printf("✗ Multiple spikes (> 3000 cycles) detected\n");
        printf("  - This suggests a REAL performance issue\n");
        printf("  - Not just system noise\n");
    }

    return 0;
}
