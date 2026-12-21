#pragma once
// Mutex-based engine alias — include this header to access MatchingEngineMutex.
// The implementation is compiled in engine/bench/matching/matching_engine_mutex.cpp.
// Include matching_engine.hpp instead if you only need the lock-free MatchingEngine.
#include "../../core/matching/matching_engine.hpp"
#include "../primitives/memory_pool_mutex.hpp"
#include "../primitives/spsc_queue_mutex.hpp"

// Mutex engine — std::mutex guards every pool allocate/deallocate and every
// queue push/pop. Same matching logic as MatchingEngine; only the synchronisation
// primitives differ. Used exclusively by --benchmark-compare.
using MatchingEngineMutex = MatchingEngineBase<
    MutexPool<Order,  1 << 16>,
    MutexQueue<Order*, 1 << 12>
>;

// Suppress re-instantiation in TUs that include this header.
// The definition lives in matching_engine_mutex.cpp.
extern template class MatchingEngineBase<
    MutexPool<Order,  1 << 16>,
    MutexQueue<Order*, 1 << 12>
>;
