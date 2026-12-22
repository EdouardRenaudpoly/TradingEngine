// Latency measurements. What each one times is described in docs/English/performance.md.
#include <gtest/gtest.h>
#include <memory>
#include <random>
#include <vector>
#include "bench_utils.hpp"
#include "book_fixture.hpp"
#include "engine/core/matching/matching_engine.hpp"

class MatchingPerformanceTest : public BookFixture {};

TEST_F(MatchingPerformanceTest, MatchNoCross) {
    for (int i = 0; i < 100; ++i) {
        add(i, 150.0, 100, Side::BUY);
        add(100 + i, 151.0, 100, Side::SELL);
    }

    std::vector<int64_t> samples;
    for (int i = 0; i < 10'000; ++i) {
        std::vector<Trade> trades;
        samples.push_back(bench::timeNs([&] { trades = book_->match(); }));
        ASSERT_TRUE(trades.empty());
    }
    bench::report("match, no cross", samples);
}

TEST_F(MatchingPerformanceTest, MatchSingleFill) {
    add(1, 150.0, 1'000'000, Side::BUY);

    std::vector<int64_t> samples;
    for (int i = 0; i < 10'000; ++i) {
        Order* sell = add(2, 150.0, 10, Side::SELL);
        ASSERT_NE(sell, nullptr);
        std::vector<Trade> trades;
        samples.push_back(bench::timeNs([&] { trades = match(sell); }));
        ASSERT_EQ(trades.size(), 1u);
    }
    bench::report("match, 1 fill", samples);
}

TEST_F(MatchingPerformanceTest, MatchSweep100Orders) {
    std::vector<int64_t> samples;
    for (int trial = 0; trial < 200; ++trial) {
        resetBook();
        for (int i = 0; i < 100; ++i) add(i, 150.0, 100, Side::SELL);
        Order* buy = add(1000, 150.0, 100 * 100, Side::BUY);
        std::vector<Trade> trades;
        samples.push_back(bench::timeNs([&] { trades = match(buy); }));
        ASSERT_EQ(trades.size(), 100u);
    }
    bench::report("match, sweep of 100 orders", samples);
}

TEST_F(MatchingPerformanceTest, MatchMixedFlow) {
    for (int i = 0; i < 50; ++i) {
        add(i, 150.00 - i * 0.01, 100, Side::BUY);
        add(100 + i, 150.01 + i * 0.01, 100, Side::SELL);
    }

    std::mt19937 rng(42);
    std::uniform_int_distribution<>  qty(50, 200);
    std::uniform_real_distribution<> offset(-0.02, 0.02);
    std::uniform_int_distribution<>  side(0, 1);

    std::vector<int64_t> samples;
    for (int i = 0; i < 10'000; ++i) {
        const bool buy = side(rng);
        const double price = (buy ? 150.01 : 149.99) + offset(rng);
        Order* o = add(200, price, qty(rng), buy ? Side::BUY : Side::SELL);
        ASSERT_NE(o, nullptr);
        samples.push_back(bench::timeNs([&] { match(o); }));
    }
    bench::report("match, mixed flow", samples);
}

TEST(EnginePerformanceTest, SubmitToTradeSingleThread) {
    auto engine = std::make_unique<MatchingEngine>();
    ASSERT_NE(engine->submit(1, "TEST", 150.0, 1'000'000, Side::BUY), nullptr);
    engine->processAll();

    std::vector<int64_t> samples;
    for (int i = 0; i < 10'000; ++i) {
        std::vector<Trade> trades;
        samples.push_back(bench::timeNs([&] {
            engine->submit(2, "TEST", 150.0, 10, Side::SELL);
            trades = engine->processAll();
        }));
        ASSERT_EQ(trades.size(), 1u);
    }
    bench::report("submit + processAll, 1 fill", samples);
}
