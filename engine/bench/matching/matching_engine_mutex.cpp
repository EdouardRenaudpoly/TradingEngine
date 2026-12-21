#include "../../core/matching/matching_engine.hpp"
#include "../primitives/memory_pool_mutex.hpp"
#include "../primitives/spsc_queue_mutex.hpp"

// Explicit instantiation of the mutex variant — compiled separately from the
// lock-free version so core/ has no dependency on bench/.
template class MatchingEngineBase<MutexPool<Order,  1 << 16>, MutexQueue<Order*, 1 << 12>>;
