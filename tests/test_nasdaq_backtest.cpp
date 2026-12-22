#include <gtest/gtest.h>
#include "../engine/core/book/price_ladder.hpp"
#include "../engine/core/primitives/memory_pool.hpp"
#include <chrono>
#include <vector>
#include <fstream>
#include <sstream>
#include <random>
#include <iomanip>
#include <cmath>
#include <algorithm>

static uint64_t measure_clock_overhead_ns() {
    std::vector<uint64_t> overheads;
    for (int i = 0; i < 10000; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        auto t1 = std::chrono::steady_clock::now();
        overheads.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
        );
    }
    std::sort(overheads.begin(), overheads.end());
    return overheads[overheads.size() / 2];
}

static const uint64_t CLOCK_OVERHEAD_NS = measure_clock_overhead_ns();

struct PerfStats {
    uint64_t min_ns, max_ns, median_ns, p90_ns, p99_ns, mean_ns;
    std::string name;
    size_t total_trades = 0;

    PerfStats(const std::string& n) : name(n) {}

    void compute(std::vector<uint64_t>& samples) {
        if (samples.empty()) return;
        std::sort(samples.begin(), samples.end());
        min_ns = samples.front();
        max_ns = samples.back();
        median_ns = samples[samples.size() / 2];
        p90_ns = samples[samples.size() * 90 / 100];
        p99_ns = samples[samples.size() * 99 / 100];
        uint64_t sum = 0;
        for (auto x : samples) sum += x;
        mean_ns = sum / samples.size();
    }

    void print() const {
        std::cout << "\n=== " << name << " ===\n";
        std::cout << "Total trades: " << total_trades << "\n";
        std::cout << "Total samples: " << (min_ns == 0 ? 0 : 1) << " (latencies measured)\n";
        std::cout << "Clock overhead: " << CLOCK_OVERHEAD_NS << " ns\n";
        std::cout << "Latencies (corrected):\n";
        std::cout << "  min=" << (int64_t(min_ns) - int64_t(CLOCK_OVERHEAD_NS)) << " ns"
                  << ", median=" << (int64_t(median_ns) - int64_t(CLOCK_OVERHEAD_NS)) << " ns"
                  << ", p90=" << (int64_t(p90_ns) - int64_t(CLOCK_OVERHEAD_NS)) << " ns"
                  << ", p99=" << (int64_t(p99_ns) - int64_t(CLOCK_OVERHEAD_NS)) << " ns"
                  << ", mean=" << (int64_t(mean_ns) - int64_t(CLOCK_OVERHEAD_NS)) << " ns"
                  << ", max=" << (int64_t(max_ns) - int64_t(CLOCK_OVERHEAD_NS)) << " ns\n";
    }
};

struct CSVOrder {
    uint64_t timestamp_ns;
    std::string symbol;
    double price;
    int32_t quantity;
    Side side;
    uint64_t trader_id;
};

std::vector<CSVOrder> load_csv(const std::string& path) {
    std::vector<CSVOrder> orders;
    std::ifstream file(path);
    std::string line;

    // Skip header
    std::getline(file, line);

    while (std::getline(file, line)) {
        if (line.empty()) continue;

        CSVOrder order;
        std::istringstream iss(line);
        std::string timestamp_str, side_str, price_str;

        std::getline(iss, timestamp_str, ',');
        std::getline(iss, order.symbol, ',');
        std::getline(iss, price_str, ',');

        std::string qty_str;
        std::getline(iss, qty_str, ',');
        std::getline(iss, side_str, ',');

        std::string trader_str;
        std::getline(iss, trader_str, ',');

        order.price = std::stod(price_str);
        order.quantity = std::stoi(qty_str);
        order.trader_id = std::stoull(trader_str);
        order.timestamp_ns = std::stoull(timestamp_str) * 1000;  // microseconds to nanoseconds
        order.side = (side_str == "BUY") ? Side::BUY : Side::SELL;

        orders.push_back(order);
    }

    return orders;
}

class NasdaqBacktestTest : public ::testing::Test {
protected:
    static constexpr std::size_t POOL_SIZE = 65536;
    MemoryPoolVersioned<Order, POOL_SIZE> pool_;
    std::map<std::string, PriceLadder> books_;

    Order* submitOrder(uint64_t trader_id, const std::string& symbol,
                       double price, int32_t qty, Side side) {
        // Create book if needed
        if (books_.find(symbol) == books_.end()) {
            books_.emplace(symbol, PriceLadder(0.0, 500.0, 0.01, POOL_SIZE));
            books_[symbol].setOrderStorage(pool_.storage_base());
        }

        Order* o = pool_.allocate();
        if (!o) return nullptr;

        static uint64_t next_id = 1;
        o->id = next_id++;
        o->trader_id = trader_id;
        o->price_cents = static_cast<int32_t>(std::round(price * 100.0));
        o->quantity = qty;
        o->remaining = qty;
        o->side = side;
        o->type = OrderType::LIMIT;
        o->status = OrderStatus::NEW;
        o->timestamp_ns = 0;
        o->next_in_level = 0xFFFFFFFFu;
        o->setSymbol(symbol.c_str());

        if (books_[symbol].insert(o)) {
            return o;
        }
        pool_.deallocate(o);
        return nullptr;
    }

    std::vector<Trade> doMatch(const std::string& symbol) {
        if (books_.find(symbol) != books_.end()) {
            return books_[symbol].match();
        }
        return {};
    }
};

// Real NASDAQ data backtest
TEST_F(NasdaqBacktestTest, NasdaqReplayLatency) {
    std::cout << "\nLoading NASDAQ data...\n";
    auto orders = load_csv("/home/douard-renaud/TradingSim/TradingSim/data/nasdaq_20030103.csv");
    std::cout << "Loaded " << orders.size() << " orders\n\n";

    std::map<std::string, std::vector<uint64_t>> symbol_latencies;
    uint64_t total_trades = 0;

    // Group by symbol for per-symbol analysis
    std::map<std::string, std::vector<CSVOrder>> orders_by_symbol;
    for (const auto& o : orders) {
        orders_by_symbol[o.symbol].push_back(o);
    }

    std::cout << "Processing " << orders_by_symbol.size() << " unique symbols\n";

    // Process each symbol's orders and measure matching latency
    for (auto& [symbol, symbol_orders] : orders_by_symbol) {
        for (const auto& csv_order : symbol_orders) {
            submitOrder(csv_order.trader_id, symbol, csv_order.price,
                       csv_order.quantity, csv_order.side);

            // Measure match latency
            auto t0 = std::chrono::steady_clock::now();
            auto trades = doMatch(symbol);
            auto t1 = std::chrono::steady_clock::now();

            uint64_t elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
            symbol_latencies[symbol].push_back(elapsed);
            total_trades += trades.size();
        }
    }

    // Aggregate and print results
    std::vector<uint64_t> all_latencies;
    for (auto& [symbol, lats] : symbol_latencies) {
        for (auto lat : lats) {
            all_latencies.push_back(lat);
        }
    }

    PerfStats stats("NASDAQ Backtest (Real Data)");
    stats.total_trades = total_trades;
    stats.compute(all_latencies);
    stats.print();

    // Per-symbol breakdown
    std::cout << "\n=== Top 10 Symbols by Latency ===\n";
    std::vector<std::pair<std::string, uint64_t>> symbol_medians;
    for (auto& [symbol, lats] : symbol_latencies) {
        if (!lats.empty()) {
            std::sort(lats.begin(), lats.end());
            uint64_t median = lats[lats.size() / 2];
            symbol_medians.push_back({symbol, median});
        }
    }
    std::sort(symbol_medians.rbegin(), symbol_medians.rend());

    for (size_t i = 0; i < std::min(size_t(10), symbol_medians.size()); ++i) {
        uint64_t corrected = symbol_medians[i].second > CLOCK_OVERHEAD_NS
                             ? symbol_medians[i].second - CLOCK_OVERHEAD_NS
                             : 0;
        std::cout << (i+1) << ". " << symbol_medians[i].first
                  << ": " << corrected << " ns (median)\n";
    }

    std::cout << "\nTotal orders processed: " << orders.size() << "\n";
    std::cout << "Total trades executed: " << total_trades << "\n";
    std::cout << "Average fill rate: "
              << (total_trades * 100.0 / orders.size()) << "%\n";

    EXPECT_GT(all_latencies.size(), size_t(0));
}

// NASDAQ sample (smaller dataset for faster testing)
TEST_F(NasdaqBacktestTest, NasdaqSampleLatency) {
    std::cout << "\nLoading NASDAQ sample data...\n";
    auto orders = load_csv("/home/douard-renaud/TradingSim/TradingSim/data/nasdaq_sample.csv");
    std::cout << "Loaded " << orders.size() << " orders\n\n";

    std::vector<uint64_t> all_latencies;
    uint64_t total_trades = 0;

    // Group by symbol
    std::map<std::string, std::vector<CSVOrder>> orders_by_symbol;
    for (const auto& o : orders) {
        orders_by_symbol[o.symbol].push_back(o);
    }

    std::cout << "Processing " << orders_by_symbol.size() << " unique symbols\n";

    for (auto& [symbol, symbol_orders] : orders_by_symbol) {
        for (const auto& csv_order : symbol_orders) {
            submitOrder(csv_order.trader_id, symbol, csv_order.price,
                       csv_order.quantity, csv_order.side);

            auto t0 = std::chrono::steady_clock::now();
            auto trades = doMatch(symbol);
            auto t1 = std::chrono::steady_clock::now();

            uint64_t elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
            all_latencies.push_back(elapsed);
            total_trades += trades.size();
        }
    }

    PerfStats stats("NASDAQ Sample (Real Data, Smaller)");
    stats.total_trades = total_trades;
    stats.compute(all_latencies);
    stats.print();

    std::cout << "\nTotal orders processed: " << orders.size() << "\n";
    std::cout << "Total trades executed: " << total_trades << "\n";
    std::cout << "Average fill rate: "
              << (total_trades * 100.0 / orders.size()) << "%\n";

    EXPECT_GT(all_latencies.size(), size_t(0));
}
