#include "engine/core/io/simulation.hpp"
#include "engine/core/matching/matching_engine.hpp"
#include "engine/bench/matching/matching_engine_mutex.hpp"
#include "engine/core/book/price_ladder.hpp"
#include "engine/bench/book/price_ladder_map.hpp"
#include "engine/core/primitives/latency.hpp"
#include <iostream>
#include <iomanip>
#include <string>
#include <cstring>
#include <cstdlib>
#include <chrono>
#include <random>
#include <thread>

static void usage(const char* prog) {
    std::cerr
        << "Usage:\n"
        << "  " << prog << " --replay <data.csv> [--output <metrics.csv>] [--db <trades.db>]\n"
        << "  " << prog << " --benchmark [--orders <N>]\n"
        << "  " << prog << " --replay-benchmark <data.csv>\n"
        << "  " << prog << " --benchmark-compare [--orders <N>]\n"
        << "  " << prog << " --benchmark-compare-book [--orders <N>]\n";
}

static void runBenchmark(int n_orders) {
    std::cout << "Benchmark: " << n_orders << " synthetic orders"
              << " (producer thread + matcher thread)\n\n";

    // Heap allocation: MemoryPool holds 65536 Orders × 64 bytes = 4 MB inline.
    // That exceeds the typical thread stack budget when combined with ASAN/sanitizers.
    auto ep     = std::make_unique<MatchingEngine>();
    auto& engine = *ep;

    static const char* symbols[] = { "AAPL", "MSFT", "TSLA" };
    static const OrderType types[] = {
        OrderType::LIMIT, OrderType::MARKET, OrderType::IOC,
        OrderType::FOK,   OrderType::POST_ONLY, OrderType::ICEBERG
    };

    // Consumer thread starts first and spins waiting for work.
    engine.startMatcherThread();
    auto t_start = std::chrono::steady_clock::now();

    // Producer runs on the main thread.
    std::mt19937                      rng(42);
    std::uniform_real_distribution<>  price_dist(148.0, 152.0);
    std::uniform_int_distribution<>   qty_dist(1, 100);
    std::uniform_int_distribution<>   side_dist(0, 1);
    std::uniform_int_distribution<>   type_dist(0, 5);
    std::uniform_int_distribution<>   peak_dist(5, 20);

    for (int i = 0; i < n_orders; ++i) {
        const char* sym   = symbols[i % 3];
        double      price = price_dist(rng);
        int32_t     qty   = qty_dist(rng);
        Side        side  = side_dist(rng) ? Side::BUY : Side::SELL;
        OrderType   type  = types[type_dist(rng)];
        int32_t     peak  = (type == OrderType::ICEBERG) ? peak_dist(rng) : 0;
        uint64_t    tid   = static_cast<uint64_t>(i % 10 + 1);

        // Spin until the queue has room (consumer may be temporarily behind).
        while (!engine.submit(tid, sym, price, qty, side, type, peak))
            std::this_thread::yield();
    }

    // Signal consumer to stop once the queue drains, then wait for it.
    engine.stopMatcherThread();
    auto t_end    = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double>(t_end - t_start).count();

    std::cout << "Processed  : " << engine.ordersProcessed() << " orders\n";
    std::cout << "Elapsed    : " << elapsed * 1000.0 << " ms\n";
    std::cout << "Throughput : "
              << static_cast<int>(engine.ordersProcessed() / elapsed)
              << " orders/sec\n";

    engine.stats().print();
    engine.latency().print();
}

static void runReplayBenchmark(const std::string& csv_path) {
    // Step 1: load CSV into memory to isolate parsing overhead from matching.
    std::cout << "Loading: " << csv_path << "\n";
    auto loaderp = std::make_unique<Simulation>();
    auto rows    = loaderp->loadCSV(csv_path);
    loaderp.reset(); // free Simulation (contains its own 4 MB engine) before creating another
    std::cout << "Loaded " << rows.size() << " orders\n\n";

    // Step 2: fresh engine, producer/consumer threads, same measurement as --benchmark.
    auto ep     = std::make_unique<MatchingEngine>();
    auto& engine = *ep;
    engine.startMatcherThread();
    auto t_start = std::chrono::steady_clock::now();

    for (const auto& r : rows) {
        while (!engine.submit(r.trader_id, r.symbol, r.price, r.quantity,
                              r.side, r.type, r.peak_size))
            std::this_thread::yield();
    }

    engine.stopMatcherThread();
    auto t_end    = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double>(t_end - t_start).count();

    std::cout << "Processed  : " << engine.ordersProcessed() << " orders\n";
    std::cout << "Elapsed    : " << elapsed * 1000.0 << " ms\n";
    std::cout << "Throughput : "
              << static_cast<int>(engine.ordersProcessed() / elapsed)
              << " orders/sec\n";

    engine.stats().print();
    engine.latency().print();
}

// Fills an engine with n_orders using the same fixed seed, returns elapsed seconds.
template<typename EngineT>
static double runEngineFor(int n_orders) {
    auto ep     = std::make_unique<EngineT>();
    auto& engine = *ep;

    static const char* symbols[] = { "AAPL", "MSFT", "TSLA" };
    static const OrderType types[] = {
        OrderType::LIMIT, OrderType::MARKET, OrderType::IOC,
        OrderType::FOK,   OrderType::POST_ONLY, OrderType::ICEBERG
    };

    engine.startMatcherThread();
    auto t_start = std::chrono::steady_clock::now();

    std::mt19937                      rng(42); // fixed seed — same workload for both variants
    std::uniform_real_distribution<>  price_dist(148.0, 152.0);
    std::uniform_int_distribution<>   qty_dist(1, 100);
    std::uniform_int_distribution<>   side_dist(0, 1);
    std::uniform_int_distribution<>   type_dist(0, 5);
    std::uniform_int_distribution<>   peak_dist(5, 20);

    for (int i = 0; i < n_orders; ++i) {
        const char* sym   = symbols[i % 3];
        double      price = price_dist(rng);
        int32_t     qty   = qty_dist(rng);
        Side        side  = side_dist(rng) ? Side::BUY : Side::SELL;
        OrderType   type  = types[type_dist(rng)];
        int32_t     peak  = (type == OrderType::ICEBERG) ? peak_dist(rng) : 0;
        uint64_t    tid   = static_cast<uint64_t>(i % 10 + 1);

        while (!engine.submit(tid, sym, price, qty, side, type, peak))
            std::this_thread::yield();
    }

    engine.stopMatcherThread();
    auto t_end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(t_end - t_start).count();
}

static void runBenchmarkCompare(int n_orders) {
    std::cout << "Lock-free vs Mutex comparison — " << n_orders
              << " orders, same seed, same workload\n\n";

    // Warm up the CPU before measuring.
    runEngineFor<MatchingEngine>(10'000);
    runEngineFor<MatchingEngineMutex>(10'000);

    double lf_s  = runEngineFor<MatchingEngine>(n_orders);
    double mtx_s = runEngineFor<MatchingEngineMutex>(n_orders);

    int lf_thr  = static_cast<int>(n_orders / lf_s);
    int mtx_thr = static_cast<int>(n_orders / mtx_s);

    const int W = 14;
    std::cout << std::fixed << std::setprecision(1);
    std::cout << std::left
              << std::setw(22) << ""
              << std::setw(W)  << "Lock-free"
              << std::setw(W)  << "Mutex"
              << "Speedup\n";
    std::cout << std::string(22 + W + W + 10, '-') << "\n";
    std::cout << std::setw(22) << "Throughput (ord/s)"
              << std::setw(W)  << lf_thr
              << std::setw(W)  << mtx_thr
              << std::setprecision(2) << static_cast<double>(lf_thr) / mtx_thr << "×\n";
    std::cout << std::setw(22) << "Elapsed (ms)"
              << std::setprecision(1)
              << std::setw(W)  << lf_s  * 1000.0
              << std::setw(W)  << mtx_s * 1000.0
              << "\n";
}

static void runBenchmarkCompareBook(int n_orders) {
    // Cap so all prices fit in PriceLadder's [0, 500] range at 0.01 tick.
    n_orders = std::min(n_orders, 100'000);

    // Two workloads measured separately:
    //
    // (1) INSERT: N distinct BUY orders at N distinct price levels.
    //     Tests priceToIdx (O(1)) vs std::map::insert (O(log n)).
    //     The book keeps growing — lookup cost increases for std::map but not for flat array.
    //
    // (2) MATCH with clustered prices: BUY/SELL pairs within a $2 window (200 levels).
    //     After each match the best price moves at most 1 tick, so updateBestBid/Ask
    //     never scans far. Tests the sequential memory scan of the match loop vs
    //     pointer-chased in-order traversal of std::map::iterator.

    std::cout << "Price ladder (flat array) vs std::map — "
              << n_orders << " orders\n\n";

    // ── Workload 1: INSERT ──────────────────────────────────────────────────────
    // N distinct BUY levels, no matching.
    std::vector<Order> insert_orders(n_orders);
    for (int i = 0; i < n_orders; ++i) {
        Order& o    = insert_orders[i];
        o.id        = static_cast<uint64_t>(i + 1);
        o.trader_id = 1;
        o.type      = OrderType::LIMIT;
        o.side      = Side::BUY;
        o.price_cents = static_cast<int32_t>(std::round((0.01 + i * 0.01) * 100.0));  // 1 … N cents
        o.quantity  = o.remaining = 10;
        o.peak_size = 0;
    }

    auto resetInsert = [&]() {
        for (auto& o : insert_orders) { o.remaining = o.quantity; o.status = OrderStatus::NEW; o.next_in_level = 0xFFFFFFFFu; }
    };

    // Warm up.
    { resetInsert(); PriceLadder    w(0, 500, 0.01, n_orders+1); for (auto& o : insert_orders) w.insert(&o); }
    { resetInsert(); PriceLadderMap w; for (auto& o : insert_orders) w.insert(&o); }

    double insert_ladder_s, insert_map_s;
    { resetInsert(); PriceLadder    book(0, 500, 0.01, n_orders+1);
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : insert_orders) book.insert(&o);
      insert_ladder_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    { resetInsert(); PriceLadderMap book;
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : insert_orders) book.insert(&o);
      insert_map_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

    // ── Workload 2: MATCH (pre-filled book, market sweep) ──────────────────────
    // Pre-fill N/2 BUY limit orders at N/2 distinct prices (500.00 down to 0.01).
    // Then time N/2 market SELL orders (qty=1 each) sweeping the book from best bid down.
    //
    // Flat array: each fill empties one level, updateBestBid scans 1 tick → O(N) total.
    // std::map:   each fill calls bids_.erase(it) → O(log N) per call → O(N log N) total.
    int half = n_orders / 2;
    std::vector<Order> bid_orders(half);
    for (int i = 0; i < half; ++i) {
        Order& o   = bid_orders[i];
        o.id       = static_cast<uint64_t>(i + 1);      // 1..half, all < order_cap_
        o.trader_id = 1;
        o.type     = OrderType::LIMIT;
        o.side     = Side::BUY;
        o.price_cents = static_cast<int32_t>((half - i));  // half*100 down to 1*100 cents
        o.quantity = o.remaining = 1;
        o.peak_size = 0;
    }
    std::vector<Order> sell_orders(half);
    for (int i = 0; i < half; ++i) {
        Order& o   = sell_orders[i];
        o.id       = static_cast<uint64_t>(half + i + 1);
        o.trader_id = 2;
        o.type     = OrderType::MARKET;
        o.side     = Side::SELL;
        o.quantity = o.remaining = 1;
        o.peak_size = 0;
    }

    auto resetBids = [&]() {
        for (auto& o : bid_orders) { o.remaining = o.quantity; o.status = OrderStatus::NEW; o.next_in_level = 0xFFFFFFFFu; }
    };
    auto resetSells = [&]() {
        for (auto& o : sell_orders) { o.remaining = o.quantity; o.status = OrderStatus::NEW; o.next_in_level = 0xFFFFFFFFu; }
    };

    // Warm up.
    { resetBids(); resetSells(); PriceLadder w(0, 500.01, 0.01, half+1);
      for (auto& o : bid_orders) w.insert(&o);
      for (auto& o : sell_orders) w.matchMarket(&o); }
    { resetBids(); resetSells(); PriceLadderMap w;
      for (auto& o : bid_orders) w.insert(&o);
      for (auto& o : sell_orders) w.matchMarket(&o); }

    double match_ladder_s, match_map_s;
    { resetBids(); resetSells(); PriceLadder book(0, 500.01, 0.01, half+1);
      for (auto& o : bid_orders) book.insert(&o);   // pre-fill, not timed
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : sell_orders) book.matchMarket(&o);
      match_ladder_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    { resetBids(); resetSells(); PriceLadderMap book;
      for (auto& o : bid_orders) book.insert(&o);   // pre-fill, not timed
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : sell_orders) book.matchMarket(&o);
      match_map_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

    // ── Print results ───────────────────────────────────────────────────────────
    int ins_l = static_cast<int>(n_orders / insert_ladder_s);
    int ins_m = static_cast<int>(n_orders / insert_map_s);
    int mat_l = static_cast<int>(n_orders / match_ladder_s);
    int mat_m = static_cast<int>(n_orders / match_map_s);

    const int W = 16;
    std::cout << std::fixed << std::left;
    std::cout << std::setw(24) << ""
              << std::setw(W)  << "Flat array"
              << std::setw(W)  << "std::map"
              << "Speedup\n";
    std::cout << std::string(24 + W + W + 8, '-') << "\n";
    std::cout << std::setw(24) << "Insert (ops/s)"
              << std::setw(W)  << ins_l
              << std::setw(W)  << ins_m
              << std::setprecision(2) << static_cast<double>(ins_l) / ins_m << "×\n";
    std::cout << std::setw(24) << "Match/sweep (ops/s)"
              << std::setw(W)  << mat_l
              << std::setw(W)  << mat_m
              << std::setprecision(2) << static_cast<double>(mat_l) / mat_m << "×\n";
    std::cout << "\n(Insert: " << n_orders << " distinct price levels — "
              << "std::map O(log n) avg " << static_cast<int>(std::log2(n_orders)) << " comparisons vs flat O(1))\n"
              << "(Match/sweep: " << half << " market sells through pre-filled book — "
              << "flat array O(N) total scan vs std::map O(N log N) tree rebalancing)\n";
}

int main(int argc, char* argv[]) {
    std::string replay_path;
    std::string replay_bench_path;
    std::string output_path;
    std::string db_path;
    bool        benchmark              = false;
    bool        benchmark_compare      = false;
    bool        benchmark_compare_book = false;
    int         n_orders               = 100'000;

    for (int i = 1; i < argc; ++i) {
        if      (!std::strcmp(argv[i], "--replay")           && i+1 < argc) replay_path       = argv[++i];
        else if (!std::strcmp(argv[i], "--replay-benchmark") && i+1 < argc) replay_bench_path = argv[++i];
        else if (!std::strcmp(argv[i], "--output")           && i+1 < argc) output_path       = argv[++i];
        else if (!std::strcmp(argv[i], "--db")               && i+1 < argc) db_path           = argv[++i];
        else if (!std::strcmp(argv[i], "--benchmark"))                       benchmark         = true;
        else if (!std::strcmp(argv[i], "--benchmark-compare"))               benchmark_compare      = true;
        else if (!std::strcmp(argv[i], "--benchmark-compare-book"))         benchmark_compare_book = true;
        else if (!std::strcmp(argv[i], "--orders")           && i+1 < argc) n_orders          = std::atoi(argv[++i]);
        else { usage(argv[0]); return 1; }
    }

    if (benchmark)                  { runBenchmark(n_orders);               return 0; }
    if (benchmark_compare)          { runBenchmarkCompare(n_orders);        return 0; }
    if (benchmark_compare_book)     { runBenchmarkCompareBook(n_orders);    return 0; }
    if (!replay_bench_path.empty()) { runReplayBenchmark(replay_bench_path); return 0; }
    if (replay_path.empty()) { usage(argv[0]); return 1; }

    try {
        Simulation sim;
        std::cout << "Replaying: " << replay_path << "\n";
        sim.replayCSV(replay_path);
        sim.printMetrics();
        if (!output_path.empty()) {
            sim.exportMetrics(output_path);
            std::cout << "Metrics exported to: " << output_path << "\n";
        }
        if (!db_path.empty()) {
            sim.exportDB(db_path);
            std::cout << "Database written to: " << db_path << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "[error] " << e.what() << "\n";
        return 1;
    }
    return 0;
}
