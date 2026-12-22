#include <gtest/gtest.h>
#include "engine/core/matching/matching_engine.hpp"
#include <vector>

static std::vector<Trade> submitAndProcess(MatchingEngine& e,
                                            uint64_t tid, const char* sym,
                                            double price, int32_t qty, Side side,
                                            OrderType type = OrderType::LIMIT,
                                            int32_t peak = 0) {
    e.submit(tid, sym, price, qty, side, type, peak);
    return e.processAll();
}

TEST(MatchingEngine, PostOnly_AcceptedWhenNoImmedateMatch) {
    MatchingEngine e;
    auto trades = submitAndProcess(e, 1, "AAPL", 150.0, 100, Side::BUY, OrderType::POST_ONLY);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(e.stats().orders_rejected, 0u);
    auto snap = e.bookSnapshot("AAPL");
    EXPECT_DOUBLE_EQ(snap.best_bid_cents / 100.0, 150.0);
}

TEST(MatchingEngine, PostOnly_RejectedWhenWouldCross) {
    MatchingEngine e;
    submitAndProcess(e, 2, "AAPL", 150.0, 100, Side::SELL, OrderType::LIMIT);
    auto trades = submitAndProcess(e, 1, "AAPL", 150.0, 100, Side::BUY, OrderType::POST_ONLY);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(e.stats().orders_rejected, 1u);
}

TEST(MatchingEngine, Iceberg_OnlyPeakVisibleInBook) {
    MatchingEngine e;
    submitAndProcess(e, 1, "AAPL", 150.0, 200, Side::BUY, OrderType::ICEBERG, 50);
    auto snap = e.bookSnapshot("AAPL");
    EXPECT_EQ(snap.bid_depth, 50);
}

TEST(MatchingEngine, Iceberg_ReplenishesAfterVisibleFilled) {
    MatchingEngine e;
    submitAndProcess(e, 2, "AAPL", 150.0, 100, Side::SELL, OrderType::ICEBERG, 30);
    auto trades = submitAndProcess(e, 1, "AAPL", 151.0, 30, Side::BUY, OrderType::MARKET);
    EXPECT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 30);
    auto snap = e.bookSnapshot("AAPL");
    EXPECT_EQ(snap.ask_depth, 30);
}

TEST(MatchingEngine, Iceberg_TotalQuantityConserved) {
    MatchingEngine e;
    submitAndProcess(e, 2, "AAPL", 150.0, 60, Side::SELL, OrderType::ICEBERG, 20);
    auto trades = submitAndProcess(e, 1, "AAPL", 0.0, 60, Side::BUY, OrderType::MARKET);
    int total_filled = 0;
    for (auto& t : trades) total_filled += t.quantity;
    EXPECT_EQ(total_filled, 60);
}

TEST(MatchingEngine, FOK_RejectedWhenInsufficientLiquidity) {
    MatchingEngine e;
    submitAndProcess(e, 2, "AAPL", 150.0, 10, Side::SELL);
    auto trades = submitAndProcess(e, 1, "AAPL", 150.0, 50, Side::BUY, OrderType::FOK);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(e.stats().orders_rejected, 1u);
}

TEST(MatchingEngine, FOK_FilledCompletely) {
    MatchingEngine e;
    submitAndProcess(e, 2, "AAPL", 150.0, 100, Side::SELL);
    auto trades = submitAndProcess(e, 1, "AAPL", 150.0, 100, Side::BUY, OrderType::FOK);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 100);
}

TEST(MatchingEngine, OTR_OrderToTradeRatio) {
    MatchingEngine e;
    submitAndProcess(e, 1, "AAPL", 149.0, 10, Side::BUY);
    submitAndProcess(e, 1, "AAPL", 148.0, 10, Side::BUY);
    submitAndProcess(e, 1, "AAPL", 147.0, 10, Side::BUY);
    submitAndProcess(e, 2, "AAPL", 148.0, 10, Side::SELL);
    EXPECT_EQ(e.stats().orders_submitted, 4u);
    EXPECT_EQ(e.stats().trades_total,     1u);
    EXPECT_DOUBLE_EQ(e.stats().orderToTradeRatio(), 4.0);
}

TEST(MatchingEngine, FillRate) {
    MatchingEngine e;
    submitAndProcess(e, 1, "AAPL", 149.0, 10, Side::BUY);
    submitAndProcess(e, 2, "AAPL", 149.0, 10, Side::SELL);
    EXPECT_EQ(e.stats().orders_submitted, 2u);
    EXPECT_GE(e.stats().fillRate(), 0.0);
    EXPECT_LE(e.stats().fillRate(), 1.0);
}

TEST(MatchingEngine, SlippageIsNonNegative) {
    MatchingEngine e;
    submitAndProcess(e, 1, "AAPL", 150.0, 100, Side::BUY);
    submitAndProcess(e, 2, "AAPL", 150.0, 100, Side::SELL);
    EXPECT_GE(e.stats().avgSlippage(), 0.0);
}

TEST(MatchingEngine, ImbalanceRange) {
    MatchingEngine e;
    submitAndProcess(e, 1, "AAPL", 150.0, 100, Side::BUY);
    submitAndProcess(e, 2, "AAPL", 150.0, 100, Side::SELL);
    EXPECT_GE(e.stats().avgImbalance(), 0.0);
    EXPECT_LE(e.stats().avgImbalance(), 1.0);
}
