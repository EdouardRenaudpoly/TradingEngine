#pragma once
#include <cstdint>
#include <cstring>

enum class Side        : uint8_t { BUY, SELL };
enum class OrderType   : uint8_t {
    LIMIT,      // standard resting order
    MARKET,     // match at any price, cancel residual
    IOC,        // Immediate-or-Cancel: fill what's available, cancel rest
    FOK,        // Fill-or-Kill: fill completely or reject entirely
    POST_ONLY,  // rejected if it would immediately match (guarantees maker rebate)
    ICEBERG     // shows only peak_size in book; replenishes from hidden qty automatically
};
enum class OrderStatus : uint8_t { NEW, PARTIAL, FILLED, CANCELLED, REJECTED };

// alignas(64): one order per cache line, no two orders share a line.
// Prices stored as integers (cents): 10050 = $100.50
// This avoids floating-point rounding issues and is faster.
struct alignas(64) Order {
    uint64_t    id           = 0;
    uint64_t    trader_id    = 0;
    int32_t     price_cents  = 0;    // Price in cents: 10050 = $100.50
    int32_t     quantity     = 0;    // total quantity (incl. hidden for ICEBERG)
    int32_t     remaining    = 0;    // current visible remaining in book
    uint64_t    timestamp_ns = 0;    // RDTSC cycles at submission
    Side        side         = Side::BUY;
    OrderType   type         = OrderType::LIMIT;
    OrderStatus status       = OrderStatus::NEW;
    uint8_t     is_iceberg   = 0;      // Fast path: skip icebergs_.find() if false
    char        symbol[8]    = {};

    // Intrusive links:
    // peak_size and next_free_idx share the same 4-byte slot (never used together)
    // peak_size: for ICEBERG orders (unused before allocation)
    // next_free_idx: for pool free-list when in pool (unused after allocation to user)
    union {
        int32_t     peak_size;      // ICEBERG only: visible tranche size
        uint32_t    next_free_idx;  // pool free-list link (only used by pool, not user)
    };

    uint32_t    next_in_level = 0xFFFFFFFFu; // index-based FIFO link: price-level FIFO

    void setSymbol(const char* s) noexcept {
        std::strncpy(symbol, s, 7);
        symbol[7] = '\0';
    }
};
static_assert(sizeof(Order) == 64, "Order must be exactly one cache line");

struct Trade {
    uint64_t buyer_id           = 0;
    uint64_t seller_id          = 0;
    int32_t  price_cents        = 0;    // Execution price in cents
    int32_t  quantity           = 0;
    uint64_t timestamp_ns       = 0;
    char     symbol[8]          = {};
    int32_t  mid_at_fill_cents  = 0;    // Mid-price at fill time (cents), for slippage calc
    float    book_imbalance     = 0.0f; // (bid_depth-ask_depth)/(bid_depth+ask_depth) at fill
};
