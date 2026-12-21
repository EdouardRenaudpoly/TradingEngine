#include "engine/core/primitives/memory_pool_versioned.hpp"
#include "engine/core/primitives/spsc_queue.hpp"
#include "engine/core/book/order_types.hpp"
#include <iostream>
#include <thread>
#include <chrono>

int main() {
    std::cout << "Testing MemoryPoolVersioned + SPSCQueue with two threads...\n";

    MemoryPoolVersioned<Order, 4096> pool;
    SPSCQueue<Order*, 1024> queue;

    std::atomic<int> produced = 0;
    std::atomic<int> consumed = 0;
    std::atomic<bool> stop_producer = false;

    // Producer thread
    auto producer = std::thread([&]() {
        std::cout << "[Producer] Starting...\n";
        for (int i = 0; i < 1000; ++i) {
            Order* o = pool.allocate();
            if (!o) {
                std::cerr << "[Producer] Failed to allocate at i=" << i << "\n";
                break;
            }
            o->id = i;
            o->trader_id = 1;

            while (!queue.push(o)) {
                std::this_thread::yield();
            }
            produced++;

            if (i % 100 == 0 && i > 0) {
                std::cout << "[Producer] Produced " << i << "\n";
            }
        }
        stop_producer = true;
        std::cout << "[Producer] Done.\n";
    });

    // Consumer thread
    auto consumer = std::thread([&]() {
        std::cout << "[Consumer] Starting...\n";
        while (!stop_producer || !queue.empty()) {
            if (auto opt = queue.pop()) {
                Order* o = *opt;
                pool.deallocate(o);
                consumed++;

                if (consumed % 100 == 0) {
                    std::cout << "[Consumer] Consumed " << consumed << "\n";
                }
            } else {
                std::this_thread::yield();
            }
        }
        std::cout << "[Consumer] Done.\n";
    });

    producer.join();
    consumer.join();

    std::cout << "\nResults:\n";
    std::cout << "Produced: " << produced << "\n";
    std::cout << "Consumed: " << consumed << "\n";

    if (produced == consumed && consumed == 1000) {
        std::cout << "✓ Success!\n";
        return 0;
    } else {
        std::cout << "✗ Mismatch!\n";
        return 1;
    }
}
