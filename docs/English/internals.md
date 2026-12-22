# Implementation

## SPSC queue

`primitives/spsc_queue.hpp`. A fixed ring buffer with one writer of `head_` and one writer of `tail_`, so no compare-and-swap is needed.

- The producer writes the slot, then stores `head_` with `release`; the consumer loads `head_` with `acquire` before reading the slot. The same pair on `tail_` protects slot reuse.
- Each side loads its own index with `relaxed`.
- The capacity is a power of two, so wrapping is a mask.
- `head_` and `tail_` are `alignas(64)` to avoid false sharing.

## Order pool

`primitives/memory_pool.hpp`. A lock-free free list over a fixed array of orders.

The head is a 32-bit `{epoch, index}` pair updated by compare-and-swap. The epoch changes on every operation, which prevents the ABA problem of a plain pointer stack: a slot popped and pushed back between the load and the CAS makes the CAS fail. With a 16-bit epoch this holds as long as fewer than 65,536 operations happen inside that window.

Both threads use the pool: the producer allocates, the matcher releases and allocates iceberg tranches. The `PoolAllocatable` concept requires a `next_free_idx` member.

## Order layout

`book/order_types.hpp`. `Order` is 64 bytes and `alignas(64)`, checked by `static_assert`. Prices are integer cents. `next_free_idx` shares a union with `peak_size`, since an order is never both free and in use.

## Price ladder

`book/price_ladder.{hpp,cpp}`. Each side is a `std::vector<Level>` indexed by `(price - min) / tick`; a level holds head, tail and total visible quantity (12 bytes). For 0.00 to 500.00 the two sides take about 1.2 MB, and the per-order arrays about 1 MB.

**Queues.** The FIFO of a level is linked by pool indices, not pointers: `Order::next_in_level` forward, and a side array `order_nodes_` for both directions. Cancellation unlinks in O(1) using the low 16 bits of the order id.

**Best price.** One bit per level marks non-empty levels. When the best level empties, the search skips empty 64-level words. The cost is still linear in the distance to the next order, and in the number of words when the side is empty (782 words). A second bitmap level would bound it.

**Callbacks.** `match`, `matchMarket` and `cancel` take the callback as a template parameter rather than `std::function`, so it can be inlined and compiles away when absent.

## Engine

`matching/matching_engine.hpp`.

- The engine is a template over pool and queue types; the mutex baseline in `bench/` reuses the same matching code.
- Books are stored in an `unordered_map` keyed by the symbol's 8 bytes read as a `uint64_t`.
- The matcher thread is a `std::jthread`. It polls the queue and yields when it is empty. On stop it drains the queue before exiting.
- Iceberg state is an `unordered_map` from order id to hidden quantity. When a visible tranche fills, a new order is allocated and inserted after the current matching pass.
- `std::vector` is used for trades and iceberg renewals, so matching does allocate on the heap.

## Timing

`primitives/latency.hpp`. Dispatch latency is measured with `rdtsc` and converted to nanoseconds using a 10 ms calibration against `steady_clock`. The conversion assumes an invariant TSC (`constant_tsc` and `nonstop_tsc` flags). `rdtsc` is not serialising, so very short intervals are approximate. Every sample is kept in memory and sorted when printed.

The tests use `steady_clock` instead and subtract its measured median overhead.
