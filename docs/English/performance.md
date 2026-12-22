# Performance

## Conditions

| | |
|---|---|
| CPU | Intel i7-13700H (laptop), threads pinned to performance cores with `taskset` |
| Frequency | `powersave` governor, turbo enabled, no core isolation |
| Toolchain | GCC 13.3, `-O3 -march=native -g` |
| OS | Linux 7.0 |

These are measurements from a shared laptop, not from a tuned server. Expect differences of tens of percent between runs.

## End-to-end benchmarks

Median of 11 runs, with the range of throughput across runs.

| Workload | Throughput (orders/s) | p50 | p95 | p99 | p99.9 |
|---|---|---|---|---|---|
| `--benchmark` (100,000 synthetic orders) | 1.53 M (1.51 to 1.56) | 186 ns | 1.52 µs | 3.62 µs | 8.18 µs |
| `--replay-benchmark` (NASDAQ sample) | 1.78 M (1.74 to 1.88) | 112 ns | 346 ns | 526 ns | 1.36 µs |

```bash
taskset -c 4,6 ./build/engine --benchmark --orders 100000
taskset -c 4,6 ./build/engine --replay-benchmark data/nasdaq_sample.csv
```

**Throughput** is orders processed divided by wall time, from the start of the producer loop to the end of the matcher thread. It includes order generation for `--benchmark`; CSV parsing is excluded from `--replay-benchmark`.

**Latency** is the time spent in `dispatchOrder()` for one order: book lookup, matching, iceberg renewals and trade annotation. It does **not** include `submit()`, the time spent in the queue, or any I/O.

**Queue wait** is printed separately and is a few milliseconds here. The producer submits faster than the matcher consumes, so the queue stays full. It reflects saturation, not the latency of an order under normal load.

The synthetic flow draws prices uniformly in [148, 152], quantities in [1, 100], over 3 symbols and the 6 order types with equal probability (seed 42): 133,180 trades, 19,527 rejections. The NASDAQ sample contains only limit orders: 26,263 trades.

## Isolated measurements

`tests/test_matching_performance.cpp`, `test_cancel_performance.cpp` and `test_nasdaq_backtest.cpp`. Single thread pinned to one core, median of 5 runs.

```bash
taskset -c 4 ./build/tests --gtest_filter='*Performance*:*Nasdaq*'
```

| Measurement | What is timed | Book state | p50 | p90 | p99 |
|---|---|---|---|---|---|
| match, no cross | `match()` returning no trade | 100 orders per side | below resolution | below resolution | below resolution |
| match, mixed flow | `match()` after inserting one order | 50 levels per side, random side and price | 33 ns | 76 ns | 110 ns |
| match, NASDAQ sample | `match()` after each insert | built from the sample | below resolution | 63 ns | 149 ns |
| match, 1 fill | `match()` producing one trade | incoming order is the only one on its side | 1036 ns | 1093 ns | 1104 ns |
| match, sweep of 100 orders | one `match()` producing 100 trades | 100 resting orders at one price | 3.20 µs | 3.50 µs | 4.42 µs |
| cancel, random in queue | `cancel()` of one order | 10,000 orders at one price | 17 ns | 29 ns | 41 ns |
| submit + processAll, 1 fill | `submit()` then `processAll()`, one trade | as "1 fill" | 1.10 µs | 1.12 µs | 1.45 µs |

The first six rows exclude order insertion, except the last one which covers the whole single-thread path. The clock overhead (about 15 to 30 ns) is subtracted; values of a few nanoseconds are not meaningful.

"1 fill" and the sweep include about 1 µs of bitmap scan because the fill empties a side of the book (see below). They are a worst case, not the cost of a typical fill.

## Comparisons

Median of 11 runs.

**Lock-free vs mutex** (`--benchmark-compare`, pool and queue swapped, same matching code):

| | Lock-free | Mutex |
|---|---|---|
| Throughput (orders/s) | 1.58 M (1.55 to 1.64) | 1.18 M (1.14 to 1.22) |

The ratio of medians is about 1.3. It varies from one series of runs to another.

**Price ladder vs `std::map`** (`--benchmark-compare-book`, 50,000 levels, single thread):

| Operation (ops/s) | Price ladder | `std::map` | Ratio |
|---|---|---|---|
| Insert, one order per level | 238 M | 11.3 M | 21x |
| Market sell emptying one level | 55.8 M | 24.2 M | 2.3x |

The `std::map` baseline also maintains an `unordered_map` from id to price, which is part of its insert cost. Levels are contiguous, the best case for the ladder.

## Profiling

Callgrind 3.22, collecting inside `dispatchOrder()` only. It counts **instructions**, not time: cache misses and branch mispredictions are not reflected.

```bash
valgrind --tool=callgrind --collect-atstart=no --toggle-collect='*dispatchOrder*' \
  ./build/engine --benchmark --orders 100000
callgrind_annotate callgrind.out.<pid>
```

### Synthetic flow (111 M instructions)

| Self cost | Share |
|---|---|
| Heap allocation (`malloc`, `free`, `operator new`) | about 27 % |
| `dispatchOrder` body | 9.0 % |
| `PriceLadder::insert` | 5.3 % |
| Release callback | 4.7 % |
| `PriceLadder::canFill` (FOK, POST_ONLY) | 3.8 % |
| `updateBestAsk` + `updateBestBid` | 3.4 % |
| `getOrCreateBook` | 2.6 % |
| `annotateAndRecord` | 2.6 % |
| `PriceLadder::snapshot` | 2.5 % |

The table lists selected entries of the flat profile; inlined standard library code is reported separately. Heap allocation comes first: the `vector<Trade>` returned by each match, the renewal list and the iceberg hash map.

### NASDAQ sample (23.1 M instructions)

| Self cost | Share |
|---|---|
| `dispatchOrder` body | 19 % |
| `memset` (allocation of the 8 books, one-off) | 19 % |
| `PriceLadder::insert` | 10 % |
| `getOrCreateBook` | 6 % |
| `PriceLadder::snapshot` | 6 % |

### Emptying a side (`submit + processAll, 1 fill`)

```bash
valgrind --tool=callgrind --collect-atstart=no --toggle-collect='*processAll*' \
  ./build/tests --gtest_filter='EnginePerformanceTest.*'
```

`updateBestAsk()` accounts for **88 %** of the instructions, about 8,200 per call: once the last ask is gone, it walks the bitmap to the end of the price range.

## Next steps

In the order suggested by the profiles:

1. Add a summary level to the price bitmap, or track the number of orders per side to skip the search when a side is empty.
2. Pass trades to a callback or a reused buffer instead of returning a new `std::vector`.
3. Replace the iceberg `unordered_map` with an array indexed by pool slot.

`perf` was not used because unprivileged access was disabled on the test machine. With it, `perf record -g ./build/engine --benchmark` would give time-based figures to confirm these results.
