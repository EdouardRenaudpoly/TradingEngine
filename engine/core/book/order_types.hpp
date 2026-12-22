#pragma once
#include <cstdint>
#include <cstring>

enum class Side        : uint8_t { BUY, SELL };
enum class OrderType   : uint8_t {
    LIMIT,
    MARKET,
    IOC,
    FOK,
    POST_ONLY,
    ICEBERG
};
enum class OrderStatus : uint8_t { NEW, PARTIAL, FILLED, CANCELLED, REJECTED };

// Prices are integer cents. One order per cache line.
struct alignas(64) Order {
    uint64_t    id           = 0;
    uint64_t    trader_id    = 0;
    int32_t     price_cents  = 0;
    int32_t     quantity     = 0;
    int32_t     remaining    = 0;
    uint64_t    timestamp_ns = 0;    // TSC cycles at submission, not nanoseconds
    Side        side         = Side::BUY;
    OrderType   type         = OrderType::LIMIT;
    OrderStatus status       = OrderStatus::NEW;
    uint8_t     is_iceberg   = 0;
    char        symbol[8]    = {};

    // Shared slot: next_free_idx is only used while the order sits in the pool free list.
    union {
        int32_t     peak_size;
        uint32_t    next_free_idx;
    };

    uint32_t    next_in_level = 0xFFFFFFFFu;

    void setSymbol(const char* s) noexcept {
        std::strncpy(symbol, s, 7);
        symbol[7] = '\0';
    }
};
static_assert(sizeof(Order) == 64, "Order must be exactly one cache line");

struct Trade {
    uint64_t buyer_id           = 0;
    uint64_t seller_id          = 0;
    int32_t  price_cents        = 0;
    int32_t  quantity           = 0;
    uint64_t timestamp_ns       = 0;
    char     symbol[8]          = {};
    int32_t  mid_at_fill_cents  = 0;
    float    book_imbalance     = 0.0f;
};
