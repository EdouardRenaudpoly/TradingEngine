// Replays the Add Order messages of data/nasdaq_sample.csv and times match() after each insert.
#include <gtest/gtest.h>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <iostream>
#include "bench_utils.hpp"
#include "engine/core/io/simulation.hpp"

TEST(NasdaqBacktestTest, SampleMatchLatency) {
    auto loader = std::make_unique<Simulation>();
    const auto rows = loader->loadCSV(std::string(DATA_DIR) + "/nasdaq_sample.csv");
    ASSERT_FALSE(rows.empty());

    auto pool = std::make_unique<MemoryPoolVersioned<Order, 65535>>();
    std::map<std::string, PriceLadder> books;
    auto release = [&](Order* filled) { pool->deallocate(filled); };

    std::vector<int64_t> samples;
    std::size_t total_trades = 0;

    for (const auto& row : rows) {
        auto [it, created] = books.try_emplace(row.symbol, 0.0, 500.0, 0.01, 65535);
        PriceLadder& book = it->second;
        if (created) book.setOrderStorage(pool->storage_base());

        Order* o = pool->allocate();
        ASSERT_NE(o, nullptr);
        o->id          = static_cast<uint64_t>(o - pool->storage_base());
        o->trader_id   = row.trader_id;
        o->price_cents = static_cast<int32_t>(std::round(row.price * 100.0));
        o->quantity    = o->remaining = row.quantity;
        o->side        = row.side;
        o->type        = OrderType::LIMIT;
        o->status      = OrderStatus::NEW;
        o->is_iceberg  = 0;
        o->setSymbol(row.symbol);
        if (!book.insert(o)) {
            pool->deallocate(o);
            continue;
        }

        std::vector<Trade> trades;
        samples.push_back(bench::timeNs([&] { trades = book.match(o, release); }));
        total_trades += trades.size();
    }

    bench::report("match, NASDAQ sample", samples);
    std::cout << "[bench] trades=" << total_trades << " symbols=" << books.size() << "\n";
    EXPECT_GT(total_trades, 0u);
}
