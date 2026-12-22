#include "matching_engine.hpp"
#include <iostream>
#include <iomanip>
#include <cstring>

void EngineStats::print() const {
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "\n=== Engine Stats ===\n";
    std::cout << "  Orders submitted   : " << orders_submitted  << "\n";
    std::cout << "  Orders filled      : " << orders_filled     << "\n";
    std::cout << "  Orders rejected    : " << orders_rejected   << "\n";
    std::cout << "  Trades executed    : " << trades_total      << "\n";
    std::cout << "  Order-to-Trade     : " << std::setprecision(2) << orderToTradeRatio() << "\n";
    std::cout << "  Fill rate          : " << fillRate() * 100.0 << " %\n";
    std::cout << "  Avg slippage/trade : " << std::setprecision(4) << avgSlippage() << "\n";
    std::cout << "  Avg imbalance    : " << std::setprecision(3) << avgImbalance() << "\n";
    std::cout << "  Avg queue wait     : " << std::setprecision(1) << avgQueueWaitNs() << " ns\n";
}

template class MatchingEngineBase<MemoryPoolVersioned<Order, (1 << 16) - 1>, SPSCQueue<Order*, 1 << 12>>;
