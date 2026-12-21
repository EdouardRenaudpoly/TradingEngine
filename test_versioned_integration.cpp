#include "engine/core/primitives/memory_pool_versioned.hpp"
#include "engine/core/primitives/spsc_queue.hpp"
#include "engine/core/book/order_types.hpp"
#include <iostream>
#include <thread>

int main() {
    std::cout << "Testing MemoryPoolVersioned + SPSCQueue integration...\n";

    MemoryPoolVersioned<Order, 4096> pool;
    SPSCQueue<Order*, 1024> queue;

    // Producer: allocate and push
    std::cout << "Producer: allocating and pushing 100 orders...\n";
    for (int i = 0; i < 100; ++i) {
        Order* o = pool.allocate();
        if (!o) {
            std::cerr << "Failed to allocate at i=" << i << "\n";
            return 1;
        }
        o->id = i;
        o->trader_id = 1;

        if (!queue.push(o)) {
            std::cerr << "Failed to push at i=" << i << "\n";
            return 1;
        }
    }

    std::cout << "Producer: done. Queue should have 100 orders.\n";

    // Consumer: pop and deallocate
    std::cout << "Consumer: popping and deallocating 100 orders...\n";
    int count = 0;
    std::optional<Order*> opt;
    while ((opt = queue.pop())) {
        Order* o = *opt;
        pool.deallocate(o);
        count++;
    }

    std::cout << "Consumer: popped " << count << " orders.\n";

    if (count == 100) {
        std::cout << "✓ Success: versioned pool + queue works!\n";
        return 0;
    } else {
        std::cout << "✗ Error: expected 100, got " << count << "\n";
        return 1;
    }
}
