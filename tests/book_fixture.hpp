#pragma once
#include <gtest/gtest.h>
#include <cmath>
#include <memory>
#include <vector>
#include "engine/core/book/price_ladder.hpp"
#include "engine/core/primitives/memory_pool.hpp"

// A single PriceLadder backed by its own pool. Order ids are pool indices, as in the engine.
class BookFixture : public ::testing::Test {
protected:
    static constexpr std::size_t POOL_SIZE = 65535;
    using Pool = MemoryPoolVersioned<Order, POOL_SIZE>;

    std::unique_ptr<Pool> pool_;
    std::unique_ptr<PriceLadder> book_;

    void SetUp() override { resetBook(); }

    void resetBook() {
        pool_ = std::make_unique<Pool>();
        book_ = std::make_unique<PriceLadder>(0.0, 500.0, 0.01, POOL_SIZE);
        book_->setOrderStorage(pool_->storage_base());
    }

    Order* add(uint64_t trader_id, double price, int32_t qty, Side side) {
        Order* o = pool_->allocate();
        if (!o) return nullptr;
        o->id          = static_cast<uint64_t>(o - pool_->storage_base());
        o->trader_id   = trader_id;
        o->price_cents = static_cast<int32_t>(std::round(price * 100.0));
        o->quantity    = qty;
        o->remaining   = qty;
        o->side        = side;
        o->type        = OrderType::LIMIT;
        o->status      = OrderStatus::NEW;
        o->is_iceberg  = 0;
        o->setSymbol("TEST");
        if (book_->insert(o)) return o;
        pool_->deallocate(o);
        return nullptr;
    }

    std::vector<Trade> match(Order* aggressive) {
        return book_->match(aggressive, [this](Order* filled) { pool_->deallocate(filled); });
    }
};
