#include <gtest/gtest.h>
#include <cstdio>
#include <fstream>
#include <memory>
#include <vector>
#include <string>
#include "engine/core/io/simulation.hpp"

namespace {

std::vector<Trade> send(MatchingEngine& e, double price, int32_t qty, Side side,
                        OrderType type = OrderType::LIMIT) {
    e.submit(1, "AAPL", price, qty, side, type, type == OrderType::ICEBERG ? 1 : 0);
    return e.processAll();
}

} // namespace

TEST(MatchingEngine, MidIsTakenBeforeMatching) {
    auto e = std::make_unique<MatchingEngine>();
    send(*e, 100.0, 10, Side::BUY);
    send(*e, 102.0, 10, Side::SELL);

    // Empties the ask side; the mid must still be the one seen on arrival.
    const auto trades = send(*e, 102.0, 10, Side::BUY);

    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].mid_at_fill_cents, 10100);
    EXPECT_FLOAT_EQ(trades[0].book_imbalance, 0.0f);
    EXPECT_DOUBLE_EQ(e->stats().avgSlippage(), 1000.0);
}

TEST(MatchingEngine, OneSidedBookHasNoMid) {
    auto e = std::make_unique<MatchingEngine>();
    send(*e, 100.0, 10, Side::BUY);

    const auto trades = send(*e, 100.0, 10, Side::SELL);

    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].mid_at_fill_cents, 0);
    EXPECT_DOUBLE_EQ(e->stats().avgSlippage(), 0.0);
}

TEST(MatchingEngine, OutOfRangeOrdersDoNotConsumeThePool) {
    auto e = std::make_unique<MatchingEngine>();
    const OrderType types[] = { OrderType::LIMIT, OrderType::IOC, OrderType::FOK,
                                OrderType::POST_ONLY, OrderType::ICEBERG };
    const std::size_t n = MatchingEngine::POOL_SIZE + 100;

    for (std::size_t i = 0; i < n; ++i) {
        const double price = i % 2 ? 600.0 : -0.01;
        ASSERT_NE(e->submit(1, "AAPL", price, 10, Side::BUY, types[i % 5], 1), nullptr) << i;
        ASSERT_TRUE(e->processAll().empty());
    }
    EXPECT_EQ(e->stats().orders_rejected, n);
}

TEST(Simulation, CountsOrdersDroppedWhenThePoolIsFull) {
    const std::string path = ::testing::TempDir() + "pool_full.csv";
    {
        std::ofstream f(path);
        f << "timestamp,symbol,price,quantity,side,trader_id\n";
        for (std::size_t i = 0; i < MatchingEngine::POOL_SIZE + 5; ++i)
            f << i << ",AAPL,100.00,1,BUY,1\n";
    }

    auto sim = std::make_unique<Simulation>();
    sim->replayCSV(path);
    std::remove(path.c_str());

    EXPECT_EQ(sim->droppedOrders(), 5u);
}
