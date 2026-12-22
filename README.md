# TradingSim

A price-time priority matching engine in C++20 for Linux/x86-64. It supports LIMIT, MARKET, IOC, FOK, POST_ONLY and ICEBERG orders, keeps one array-indexed book per symbol, and hands orders from the producer to the matcher thread through a lock-free SPSC queue.

## Build

Requires a C++20 compiler (tested with GCC 13.3), CMake 3.14 or later, and network access on the first configure to fetch GoogleTest. SQLite is vendored.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

## Tests

```bash
ctest --test-dir build --output-on-failure

# Latency measurements (printed, not asserted)
./build/tests --gtest_filter='*Performance*:*Nasdaq*'
```

## Benchmarks

```bash
./build/engine --benchmark --orders 100000                 # synthetic flow, two threads
./build/engine --replay-benchmark data/nasdaq_sample.csv   # recorded flow, two threads
./build/engine --benchmark-compare --orders 100000         # lock-free vs mutex
./build/engine --benchmark-compare-book                    # price ladder vs std::map
```

## Replay

```bash
./build/engine --replay data/sample_data.csv [--output metrics.csv] [--db trades.db]
```

Input format: `timestamp,symbol,price,quantity,side,trader_id[,type[,peak_size]]`

## Documentation

| | English | Français |
|---|---|---|
| Overview | [overview](docs/English/overview.md) | [aperçu](docs/Francais/apercu.md) |
| Implementation | [internals](docs/English/internals.md) | [technique](docs/Francais/technique.md) |
| Performance | [performance](docs/English/performance.md) | [performance](docs/Francais/performance.md) |

Known limitations are listed in the [overview](docs/English/overview.md#known-limitations).
