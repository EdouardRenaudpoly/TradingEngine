# MemoryPoolVersioned Integration Debug

## Status: ✓ Pool works, ⚠️ MatchingEngine integration hangs

### What We Know Works ✓

1. **Pool isolated tests** (`pool_spike_debug.cpp`)
   - 20k alloc/dealloc pairs: **PASS**
   - p50: 19.9ns vs Treiber 26.0ns (23% faster!)
   - No crashes, no hangs

2. **Pool + Queue single-threaded** (`test_versioned_integration.cpp`)
   - 100 orders: **PASS**
   - Allocate, push, pop, deallocate: works perfectly

3. **Pool + Queue concurrent** (`test_versioned_threaded.cpp`)
   - 1000 orders, producer/consumer threads: **PASS**
   - Both threads work fine together

4. **Pool stress test** (`test_versioned_stress.cpp`)
   - 10 threads × 10k alloc/dealloc: **PASS**
   - No contention issues

5. **MatchingEngine-like flow** (`test_matching_debug.cpp`)
   - 100k orders with matching-like logic: **PASS** ✓
   - Producer submits, consumer processes: works!
   - But: needs to disable logging (too verbose)

### What Doesn't Work ⚠️

**MatchingEngine.benchmark()**
- With `--orders 100000`
- Compiles fine
- Starts fine: "Engine Benchmark: 100000 orders..."
- Then hangs indefinitely
- No output, no crash, just stuck

### Hypothesis

The bug is NOT in the pool itself. It's in `MatchingEngine.processAll()` logic:
- Likely: infinite loop in `dispatchOrder()` or matching logic
- Possibly: deadlock in PriceLadder or Order reuse
- NOT: basic alloc/dealloc (all tests pass)

### Investigation Steps

1. **Add debug logging to MatchingEngine.processAll()**
   ```cpp
   int orders_processed = 0;
   while (!queue_.empty()) {
       std::cerr << "Processing order " << orders_processed << "\n";
       Order* order = /* pop from queue */;
       dispatchOrder(order);
       orders_processed++;
       if (orders_processed % 1000 == 0) {
           std::cerr << "Processed " << orders_processed << " orders\n";
       }
   }
   ```

2. **Check if it's the matching logic or Order initialization**
   - Try a no-op dispatcher: just dealloc without matching
   - See if it still hangs

3. **Profile the hang**
   ```bash
   # In another terminal
   strace -p $(pgrep engine) 2>&1 | head -30
   ```

4. **Swap back to Treiber pool**
   - Change `memory_pool_versioned.hpp` back to `memory_pool.hpp`
   - See if benchmark works (confirms MatchingEngine works with Treiber)

### Key Files

- `/engine/core/primitives/memory_pool_versioned.hpp` - The pool implementation
- `/engine/core/matching/matching_engine.hpp` - Main engine (using pool)
- `/engine/core/matching/matching_engine.cpp` - Instantiation
- `/test_matching_debug.cpp` - Minimal reproduction (working!)

### Quick Test Commands

```bash
cd build_comparison

# Versioned pool tests (all pass)
./pool_spike_debug           # 20k cycles: OK
./test_versioned_integration # Single-threaded: OK
./test_versioned_threaded    # Multi-threaded: OK
./test_versioned_stress      # Stress: OK
./test_matching_debug        # Matching-like: OK

# Full engine (hangs)
./engine --benchmark --orders 100000  # HANGS
```

## Next Steps

1. Add logging to `processAll()` and see where it gets stuck
2. Try no-op dispatcher to isolate matching logic
3. Check if Order reuse (deallocate/allocate cycle) causes issues
4. Consider: does the versioned pool have different memory layout that breaks something?

