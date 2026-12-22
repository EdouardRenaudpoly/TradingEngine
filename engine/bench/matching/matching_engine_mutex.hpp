#pragma once
#include "../../core/matching/matching_engine.hpp"
#include "../primitives/memory_pool_mutex.hpp"
#include "../primitives/spsc_queue_mutex.hpp"

// Same matching logic with mutex-protected pool and queue; baseline for --benchmark-compare.
using MatchingEngineMutex = MatchingEngineBase<
    MutexPool<Order,  1 << 16>,
    MutexQueue<Order*, 1 << 12>
>;

extern template class MatchingEngineBase<
    MutexPool<Order,  1 << 16>,
    MutexQueue<Order*, 1 << 12>
>;
