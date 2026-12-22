# Overview

TradingSim is a price-time priority matching engine: it receives orders, keeps one order book per symbol, and produces trades. It is a study project, not a production exchange core.

## Architecture

```
CSV file / generator
        |  submit()                 producer thread
        v
   MemoryPool  ->  SPSCQueue
                      |  processAll()   matcher thread
                      v
                 dispatchOrder()
                      v
             PriceLadder (one per symbol)
                      v
             trades -> stats, Metrics, TradeStore (SQLite)
```

- `MatchingEngine` owns the order pool, the queue, the books and the iceberg state.
- `PriceLadder` is the book of one symbol: one array of price levels per side.
- `MemoryPoolVersioned` preallocates 65,535 `Order` objects.
- `SPSCQueue` is a ring buffer of 4,096 slots (4,095 usable).

`submit()` takes an order from the pool, stamps it with the TSC and pushes it on the queue. `processAll()` pops each order, matches it according to its type, and records the dispatch latency.

The engine runs either single-threaded (`submit()` then `processAll()`, used by `--replay` and most tests) or with a dedicated matcher thread (`startMatcherThread()`, used by the benchmarks).

## Order types

| Type | Behaviour |
|---|---|
| LIMIT | Matches what crosses, rests the remainder. |
| MARKET | Takes liquidity at any price, cancels the remainder. |
| IOC | Matches up to its limit price, cancels the remainder. |
| FOK | Rejected unless the visible quantity can fill it entirely. |
| POST_ONLY | Rejected if it would match on arrival. |
| ICEBERG | Shows `peak_size`; each new tranche joins the back of the queue at its price. |

Book range is 0.00 to 500.00 with a tick of 0.01. Symbols are at most 7 characters.

## Input and output

CSV columns: `timestamp,symbol,price,quantity,side,trader_id[,type[,peak_size]]`. `side` is `BUY` or `SELL`; `type` is one of the names above and defaults to `LIMIT`.

- `--output <file>` writes per-trader metrics as CSV.
- `--db <file>` writes a SQLite database with a `trades` table (`symbol`, `buyer_id`, `seller_id`, `price`, `quantity`, `timestamp_ns`, `mid_at_fill`, `book_imbalance`) and a `trader_metrics` table (`trader_id`, `pnl`, `volume`, `trade_count`, `vwap`, `slippage`).

Units: `trades.price` and `trades.mid_at_fill` are in dollars. `pnl`, `vwap` and `slippage` are in cents. `pnl` is the net cash flow (sales minus purchases), not marked to market. `timestamp_ns` holds TSC cycles despite its name.

`mid_at_fill` and `book_imbalance` describe the book as it was when the aggressive order arrived. `mid_at_fill` is 0 when one side was empty; such trades are left out of slippage. Orders priced outside the book range are rejected.

## Market data

`data/nasdaq_sample.csv` holds the first 50,000 Add Order messages of the NASDAQ ITCH v2 file of 3 January 2003 for MSFT, CSCO, INTC, KLAC, DELL, GE, IBM and SUNW. Cancels and executions are not replayed, so the resulting book is not the historical one. The `trader_id` column holds the ITCH order reference number, so per-trader metrics carry no meaning on this data.

`tools/itch_to_csv.py` converts an ITCH v2 text file (`--help` lists the filters).

## Known limitations

- The pool caps the number of live orders at 65,535. Beyond it, `--replay` drops new orders and reports how many; `--replay-benchmark` and `--benchmark` stop with an error. A full NASDAQ day exceeds this limit.
- `PriceLadder` supports cancellation, but `MatchingEngine` exposes no cancel or modify call.
- Order ids are pool indices and are reused.
- Emptying one side of a book triggers a scan of the price bitmap (see [performance](performance.md)).
- A book is allocated on the first order of its symbol, on the matching thread.
- No persistence of the book, no network gateway, no risk checks.

## Layout

```
engine/core/book/        order types, price ladder
engine/core/matching/    matching engine, per-trader metrics
engine/core/primitives/  memory pool, SPSC queue, TSC timing
engine/core/io/          CSV replay, SQLite persistence
engine/bench/            std::map book and mutex pool/queue, for comparisons only
tests/                   unit tests and latency measurements
```
