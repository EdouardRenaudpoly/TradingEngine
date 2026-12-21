#include "engine/core/primitives/memory_pool_versioned.hpp"
#include "engine/core/primitives/spsc_queue.hpp"
#include "engine/core/book/order_types.hpp"
#include <iostream>
#include <thread>
#include <chrono>

int main() {
    std::cout << "Testing MatchingEngine-like flow with MemoryPoolVersioned...\n\n";

    MemoryPoolVersioned<Order, 65536> pool;  // Same as MatchingEngine
    SPSCQueue<Order*, 4096> queue;  // Same as MatchingEngine

    std::atomic<bool> stop_flag = false;
    std::atomic<int> submitted = 0;
    std::atomic<int> processed = 0;

    // Producer: submit orders (like submit())
    auto producer = std::thread([&]() {
        std::cout << "[Producer] Starting submission thread...\n";
        for (int i = 0; i < 100000; ++i) {
            std::cout << "[Producer] Allocating order " << i << "\n";
            Order* order = pool.allocate();

            if (!order) {
                std::cerr << "[Producer] FAILED to allocate at i=" << i << "\n";
                break;
            }

            // Initialize order like MatchingEngine does
            order->id = i;
            order->trader_id = 1;
            order->side = Side::BUY;
            order->price = 100.0;
            order->quantity = 10;
            order->type = OrderType::LIMIT;
            order->peak_size = 0;  // Not an iceberg

            std::cout << "[Producer] Pushing order " << i << "\n";
            if (!queue.push(order)) {
                std::cerr << "[Producer] FAILED to push at i=" << i << "\n";
                break;
            }

            submitted++;
            if (i % 10 == 0 && i > 0) {
                std::cout << "[Producer] Submitted " << i << " orders\n";
            }
        }
        stop_flag = true;
        std::cout << "[Producer] Done submitting.\n";
    });

    // Consumer: process orders (like matcherLoop)
    auto consumer = std::thread([&]() {
        std::cout << "[Consumer] Starting matcher thread...\n";

        while (!stop_flag || !queue.empty()) {
            // Try to pop an order
            if (auto opt = queue.pop()) {
                Order* order = *opt;
                std::cout << "[Consumer] Processing order " << order->id << "\n";

                // Simulate matching (do nothing, just hold it)
                std::this_thread::sleep_for(std::chrono::microseconds(1));

                // Deallocate when done (like dispatchOrder finishes)
                std::cout << "[Consumer] Deallocating order " << order->id << "\n";
                pool.deallocate(order);
                processed++;

                if (processed % 10 == 0) {
                    std::cout << "[Consumer] Processed " << processed << " orders\n";
                }
            } else {
                std::this_thread::yield();
            }
        }

        std::cout << "[Consumer] Done processing.\n";
    });

    // Wait with timeout
    auto start = std::chrono::steady_clock::now();
    producer.join();
    consumer.join();
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start
    );

    std::cout << "\n=== Results ===\n";
    std::cout << "Submitted: " << submitted << "\n";
    std::cout << "Processed: " << processed << "\n";
    std::cout << "Time: " << elapsed.count() << "s\n";

    if (submitted == processed && processed == 100000) {
        std::cout << "✓ Success!\n";
        return 0;
    } else {
        std::cout << "✗ Mismatch!\n";
        return 1;
    }
}
