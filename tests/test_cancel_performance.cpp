#include <gtest/gtest.h>
#include <random>
#include <algorithm>
#include <vector>
#include "bench_utils.hpp"
#include "book_fixture.hpp"

class CancelPerformanceTest : public BookFixture {
protected:
    std::mt19937 rng_{42};
};

TEST_F(CancelPerformanceTest, SimpleCancelCorrectness) {
    Order* o1 = add(1, 100.0, 100, Side::BUY);
    Order* o2 = add(2, 100.0, 200, Side::BUY);
    Order* o3 = add(3, 100.0, 300, Side::BUY);

    ASSERT_NE(o1, nullptr);
    ASSERT_NE(o2, nullptr);
    ASSERT_NE(o3, nullptr);
    EXPECT_EQ(o1->status, OrderStatus::NEW);
    EXPECT_EQ(o2->status, OrderStatus::NEW);
    EXPECT_EQ(o3->status, OrderStatus::NEW);

    bool cancelled = book_->cancel(o2->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(o2->status, OrderStatus::CANCELLED);

    EXPECT_EQ(o1->status, OrderStatus::NEW);
    EXPECT_EQ(o3->status, OrderStatus::NEW);

    bool re_cancelled = book_->cancel(o2->id);
    EXPECT_FALSE(re_cancelled);
}

TEST_F(CancelPerformanceTest, CancelHead) {
    Order* o1 = add(1, 100.0, 100, Side::BUY);
    Order* o2 = add(2, 100.0, 200, Side::BUY);

    bool cancelled = book_->cancel(o1->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(o1->status, OrderStatus::CANCELLED);
    EXPECT_EQ(o2->status, OrderStatus::NEW);
}

TEST_F(CancelPerformanceTest, CancelTail) {
    Order* o1 = add(1, 100.0, 100, Side::BUY);
    Order* o2 = add(2, 100.0, 200, Side::BUY);

    bool cancelled = book_->cancel(o2->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(o1->status, OrderStatus::NEW);
    EXPECT_EQ(o2->status, OrderStatus::CANCELLED);
}

TEST_F(CancelPerformanceTest, CancelFromLongQueue) {
    std::vector<Order*> queue_orders;
    for (int i = 0; i < 1000; ++i) {
        Order* o = add(i % 100, 150.0, 100, Side::BUY);
        queue_orders.push_back(o);
    }

    Order* target = queue_orders[500];
    bool cancelled = book_->cancel(target->id);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(target->status, OrderStatus::CANCELLED);

    EXPECT_EQ(queue_orders[499]->status, OrderStatus::NEW);
    EXPECT_EQ(queue_orders[501]->status, OrderStatus::NEW);
}

TEST_F(CancelPerformanceTest, CancelLatency) {
    std::vector<Order*> queue;
    for (int i = 0; i < 10'000; ++i) queue.push_back(add(i % 100, 150.0, 100, Side::BUY));
    std::shuffle(queue.begin(), queue.end(), rng_);

    std::vector<int64_t> samples;
    for (int i = 0; i < 5'000; ++i) {
        bool cancelled = false;
        samples.push_back(bench::timeNs([&] { cancelled = book_->cancel(queue[i]->id); }));
        ASSERT_TRUE(cancelled);
    }
    bench::report("cancel, random in queue", samples);
}

TEST_F(CancelPerformanceTest, RandomCancelStress) {
    std::vector<Order*> all_orders;
    std::vector<std::vector<Order*>> price_levels;

    for (int price_level = 100; price_level <= 110; ++price_level) {
        std::vector<Order*> level;
        for (int i = 0; i < 100; ++i) {
            Order* o = add(i % 50, price_level * 1.0, 100, Side::BUY);
            level.push_back(o);
            all_orders.push_back(o);
        }
        price_levels.push_back(level);
    }

    std::uniform_int_distribution<> price_dist(0, price_levels.size() - 1);
    std::uniform_int_distribution<> order_dist(0, 99);

    int successful = 0, failed = 0;
    for (int i = 0; i < 500; ++i) {
        int p_idx = price_dist(rng_);
        int o_idx = order_dist(rng_);
        Order* target = price_levels[p_idx][o_idx];

        if (target->status == OrderStatus::NEW) {
            bool cancelled = book_->cancel(target->id);
            EXPECT_TRUE(cancelled);
            successful++;
        } else {
            bool should_fail = book_->cancel(target->id);
            EXPECT_FALSE(should_fail);
            failed++;
        }
    }
    EXPECT_GT(successful, 0);
    EXPECT_EQ(successful + failed, 500);
}
