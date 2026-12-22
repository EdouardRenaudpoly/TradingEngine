#pragma once
#include "../book/order_types.hpp"
#include "../matching/metrics.hpp"
#include <string>
#include <vector>

#ifdef HAVE_SQLITE3
#  include "third_party/sqlite/sqlite3.h"
#endif

class TradeStore {
public:
    explicit TradeStore(const std::string& path);
    ~TradeStore();

    TradeStore(const TradeStore&)            = delete;
    TradeStore& operator=(const TradeStore&) = delete;

    void insertTrades(const std::vector<Trade>& trades);
    void insertMetrics(const Metrics& metrics);

    static constexpr bool available() noexcept {
#ifdef HAVE_SQLITE3
        return true;
#else
        return false;
#endif
    }

private:
#ifdef HAVE_SQLITE3
    sqlite3*      db_   = nullptr;
    sqlite3_stmt* ins_trade_   = nullptr;
    sqlite3_stmt* ins_metrics_ = nullptr;

    void exec(const char* sql);
    void createSchema();
    void prepareStatements();
#endif
};
