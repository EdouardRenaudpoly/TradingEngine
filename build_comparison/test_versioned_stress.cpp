#include "engine/core/primitives/memory_pool_versioned.hpp"
#include "engine/core/book/order_types.hpp"
#include <iostream>
#include <vector>
#include <thread>

int main() {
    std::cout << "Stress test: massive alloc/dealloc cycles\n";

    MemoryPoolVersioned<Order, 65536> pool;
    std::vector<std::thread> threads;
    std::atomic<int> errors = 0;

    // 10 threads, each doing 10k alloc/dealloc pairs
    for (int t = 0; t < 10; ++t) {
        threads.emplace_back([&, t]() {
            std::vector<Order*> allocated;

            for (int i = 0; i < 10000; ++i) {
                Order* o = pool.allocate();
                if (!o) {
                    std::cerr << "[Thread " << t << "] Allocate failed at i=" << i << "\n";
                    errors++;
                    break;
                }
                allocated.push_back(o);

                if (allocated.size() >= 100) {
                    for (auto* node : allocated) {
                        pool.deallocate(node);
                    }
                    allocated.clear();
                }
            }

            // Dealloc remaining
            for (auto* node : allocated) {
                pool.deallocate(node);
            }

            std::cout << "[Thread " << t << "] Done\n";
        });
    }

    for (auto& th : threads) {
        th.join();
    }

    std::cout << "Errors: " << errors << "\n";
    return errors > 0 ? 1 : 0;
}
