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
#include <algorithm>
#include <vector>
#include <memory>
#include <cmath>
#include <map>

static void usage(const char* prog) {
    std::cerr
        << "Usage:\n"
        << "  " << prog << " --replay <data.csv> [--output <metrics.csv>] [--db <trades.db>]\n"
        << "  " << prog << " --benchmark [--orders <N>]\n"
        << "  " << prog << " --replay-benchmark <data.csv>\n"
        << "  " << prog << " --benchmark-compare [--orders <N>]\n"
        << "  " << prog << " --benchmark-compare-book [--orders <N>]\n";
}

// submit() fails when the queue or the pool is full. The queue drains on its own;
// the pool does not once it is filled with resting orders.
template<typename EngineT>
static void submitBlocking(EngineT& engine, uint64_t already_submitted,
                           uint64_t trader_id, const char* symbol, double price,
                           int32_t qty, Side side, OrderType type, int32_t peak) {
    for (;;) {
        const bool drained = engine.ordersProcessed() == already_submitted;
        if (engine.submit(trader_id, symbol, price, qty, side, type, peak)) return;
        if (drained) {
            std::cerr << "[error] order pool exhausted after " << already_submitted
                      << " orders (too many resting orders)\n";
            std::exit(1);
        }
        std::this_thread::yield();
    }
}

static void runBenchmark(int n_orders) {
    std::cout << "Benchmark: " << n_orders << " synthetic orders"
              << " (producer thread + matcher thread)\n\n";

    auto ep     = std::make_unique<MatchingEngine>();
    auto& engine = *ep;

    static const char* symbols[] = { "AAPL", "MSFT", "TSLA" };
    static const OrderType types[] = {
        OrderType::LIMIT, OrderType::MARKET, OrderType::IOC,
        OrderType::FOK,   OrderType::POST_ONLY, OrderType::ICEBERG
    };

    engine.startMatcherThread();
    auto t_start = std::chrono::steady_clock::now();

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

        submitBlocking(engine, static_cast<uint64_t>(i), tid, sym, price, qty, side, type, peak);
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

static void runReplayBenchmark(const std::string& csv_path) {
    std::cout << "Loading: " << csv_path << "\n";
    auto loaderp = std::make_unique<Simulation>();
    auto rows    = loaderp->loadCSV(csv_path);
    loaderp.reset();
    std::cout << "Loaded " << rows.size() << " orders\n\n";

    auto ep     = std::make_unique<MatchingEngine>();
    auto& engine = *ep;
    engine.startMatcherThread();
    auto t_start = std::chrono::steady_clock::now();

    uint64_t submitted = 0;
    for (const auto& r : rows) {
        submitBlocking(engine, submitted++, r.trader_id, r.symbol, r.price, r.quantity,
                       r.side, r.type, r.peak_size);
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

        submitBlocking(engine, static_cast<uint64_t>(i), tid, sym, price, qty, side, type, peak);
    }

    engine.stopMatcherThread();
    auto t_end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(t_end - t_start).count();
}

static void runBenchmarkCompare(int n_orders) {
    std::cout << "Lock-free vs Mutex comparison - " << n_orders
              << " orders, same seed, same workload\n\n";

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
              << std::setprecision(2) << static_cast<double>(lf_thr) / mtx_thr << "x\n";
    std::cout << std::setw(22) << "Elapsed (ms)"
              << std::setprecision(1)
              << std::setw(W)  << lf_s  * 1000.0
              << std::setw(W)  << mtx_s * 1000.0
              << "\n";
}

static void runBenchmarkCompareBook(int n_orders) {
    // Prices are 1..n_orders cents and must fit the ladder's [0, 500] range.
    n_orders = std::min(n_orders, 50'000);

    std::cout << "Price ladder (flat array) vs std::map - "
              << n_orders << " orders\n\n";

    std::vector<Order> insert_orders(n_orders);
    for (int i = 0; i < n_orders; ++i) {
        Order& o    = insert_orders[i];
        o.id        = static_cast<uint64_t>(i + 1);
        o.trader_id = 1;
        o.type      = OrderType::LIMIT;
        o.side      = Side::BUY;
        o.price_cents = static_cast<int32_t>(std::round((0.01 + i * 0.01) * 100.0));
        o.quantity  = o.remaining = 10;
        o.peak_size = 0;
    }

    auto resetInsert = [&]() {
        for (auto& o : insert_orders) { o.remaining = o.quantity; o.status = OrderStatus::NEW; o.next_in_level = 0xFFFFFFFFu; }
    };

    { resetInsert(); PriceLadder    w(0, 500, 0.01, n_orders+1); w.setOrderStorage(insert_orders.data()); for (auto& o : insert_orders) w.insert(&o); }
    { resetInsert(); PriceLadderMap w; w.setOrderStorage(insert_orders.data()); for (auto& o : insert_orders) w.insert(&o); }

    double insert_ladder_s, insert_map_s;
    { resetInsert(); PriceLadder    book(0, 500, 0.01, n_orders+1);
      book.setOrderStorage(insert_orders.data());
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : insert_orders) book.insert(&o);
      insert_ladder_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    { resetInsert(); PriceLadderMap book;
      book.setOrderStorage(insert_orders.data());
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : insert_orders) book.insert(&o);
      insert_map_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

    int half = n_orders / 2;
    std::vector<Order> bid_orders(half);
    for (int i = 0; i < half; ++i) {
        Order& o   = bid_orders[i];
        o.id       = static_cast<uint64_t>(i + 1);
        o.trader_id = 1;
        o.type     = OrderType::LIMIT;
        o.side     = Side::BUY;
        o.price_cents = static_cast<int32_t>((half - i));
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

    { resetBids(); resetSells(); PriceLadder w(0, 500.01, 0.01, half+1); w.setOrderStorage(bid_orders.data());
      for (auto& o : bid_orders) w.insert(&o);
      for (auto& o : sell_orders) w.matchMarket(&o); }
    { resetBids(); resetSells(); PriceLadderMap w; w.setOrderStorage(bid_orders.data());
      for (auto& o : bid_orders) w.insert(&o);
      for (auto& o : sell_orders) w.matchMarket(&o); }

    double match_ladder_s, match_map_s;
    { resetBids(); resetSells(); PriceLadder book(0, 500.01, 0.01, half+1); book.setOrderStorage(bid_orders.data());
      for (auto& o : bid_orders) book.insert(&o);
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : sell_orders) book.matchMarket(&o);
      match_ladder_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    { resetBids(); resetSells(); PriceLadderMap book; book.setOrderStorage(bid_orders.data());
      for (auto& o : bid_orders) book.insert(&o);
      auto t0 = std::chrono::steady_clock::now();
      for (auto& o : sell_orders) book.matchMarket(&o);
      match_map_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

    int ins_l = static_cast<int>(n_orders / insert_ladder_s);
    int ins_m = static_cast<int>(n_orders / insert_map_s);
    int mat_l = static_cast<int>(half / match_ladder_s);
    int mat_m = static_cast<int>(half / match_map_s);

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
              << std::setprecision(2) << static_cast<double>(ins_l) / ins_m << "x\n";
    std::cout << std::setw(24) << "Match/sweep (ops/s)"
              << std::setw(W)  << mat_l
              << std::setw(W)  << mat_m
              << std::setprecision(2) << static_cast<double>(mat_l) / mat_m << "x\n";
    std::cout << "\nInsert: " << n_orders << " orders, one per price level\n"
              << "Match/sweep: " << half << " market sells, each emptying one level\n";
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
