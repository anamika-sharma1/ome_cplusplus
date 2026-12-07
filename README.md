# Low-Latency Limit Order Book & Matching Engine (C++17)

A single-instrument limit order book with price-time priority matching,
built for low latency: no heap allocation on the hot path, O(1) add,
cancel and level lookup, and compile-time event dispatch.

## Features

- **Order types:** Limit, Market, IOC (immediate-or-cancel)
- **Operations:** add, cancel, modify (reduce in place keeps priority;
  price change or size increase loses priority, as on real exchanges)
- **Matching:** price-time priority (FIFO within a level), trades at the
  maker's price, multi-level sweeps
- **Validation:** rejects invalid quantity, out-of-range price, invalid or
  duplicate order id, unknown order, pool exhaustion
- 21 unit tests (105 checks), clean under AddressSanitizer and UBSan
- Benchmark with realistic order flow and per-operation latency percentiles

## Build and run

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

./build/lob_tests            # unit tests
./build/lob_demo             # walkthrough printing trades and the book
taskset -c 2 ./build/lob_bench 5000000   # benchmark, pinned to core 2
```

Debug build with sanitizers:

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j && ./build-debug/lob_tests
```

## Benchmark results

5M operations: 55% limit adds (10% of them aggressive), 5% market/IOC,
35% cancels, 5% modifies, around a random-walking mid price.

| Metric | Result |
|---|---|
| Throughput | **47 M ops/sec** (21 ns/op average) |
| Latency p50 | 47 ns |
| Latency p99 | 179 ns |
| Latency p99.9 | 377 ns |

Measured in a shared single-core VM with `std::chrono::steady_clock`
(adds ~20 ns per sample). Max latency (~2 ms) is OS scheduling noise,
not the book. **Re-run on your own machine with `taskset` and replace
these numbers before putting them on your resume.**

## Design decisions

### Prices are integer ticks
Floating-point prices cause rounding errors and inexact equality checks.
Integer ticks are exact, and they double as array indices.

### Price levels in flat arrays
`bids_` and `asks_` are `std::vector<PriceLevel>` indexed by
`price - minPrice`. Finding a level is one subtraction and one memory
access, with no tree traversal and no pointer chasing.

The trade-off is a fixed price range chosen up front, plus memory for
empty levels (32 bytes each). For an instrument with a known price band
(exchanges publish daily price limits), this is acceptable.

A `std::map<Price, Level>` is the textbook alternative. It is O(log n),
and every node is a separate heap allocation scattered through memory,
which means cache misses on every lookup.

### Intrusive doubly linked list per level
Each `Order` holds its own `prev`/`next` pointers, so a level is just
`head`/`tail`. Matching pops from the head; new orders append at the tail;
cancelling from the middle is O(1) given the order pointer. No separate
list nodes are allocated.

### Object pool
All `Order` objects are preallocated once. `acquire()` and `release()`
are a vector push/pop. `new`/`malloc` on the hot path cause unpredictable
latency spikes (locks, page faults, fragmentation), which is why they are
avoided. The free list is LIFO, so a just-freed order, still hot in cache,
is reused first.

### Order id → pointer as a direct-indexed vector
Cancel and modify look up `orderIndex_[id]`, an O(1) array access with no
hashing. This assumes ids are dense integers below a known bound, which is
how exchanges typically assign them. With arbitrary ids, an open-addressing
hash map would be the next choice (`std::unordered_map` is node-based and
allocates per insert).

### Best bid/ask tracked as indices
Top of book is always O(1). When the best level empties, the engine scans
to the next non-empty level. This is fast when the book is dense near the
top, which is the usual case; see "Extensions" for bounding it.

### Listener as a template parameter
`OrderBook<Listener>` calls `listener_.onTrade(...)` directly, so the
compiler can inline it. A virtual interface would cost an indirect call
on every event and block inlining.

## Complexity

| Operation | Cost |
|---|---|
| Add (no match) | O(1) |
| Cancel | O(1), plus a scan if the best level empties |
| Modify (reduce) | O(1) |
| Match | O(fills + levels crossed) |
| Best bid / ask | O(1) |

## Interview questions to prepare for

Be ready to answer these about your own code:

- Why not `std::map`? Why not `std::list`? (cache locality, allocations)
- What happens if the price goes outside your range? How would you handle
  it in production? (reject; re-center the array; or tiered structure)
- How large is `Order`? Does it fit in a cache line? What about
  `PriceLevel`? Would reordering fields help?
- Why is the free list LIFO?
- What is your p99 vs p50, and where does the tail come from?
  (cache misses on cold levels, long scans after a level empties, OS
  interrupts, page faults on first touch)
- How would you make this multi-threaded? (usually you don't: one thread
  per instrument, fed by a lock-free SPSC queue)
- How would you handle thousands of instruments?
- How would you measure latency more precisely? (`rdtsc`/`rdtscp`,
  isolated cores, `perf stat` for cache misses)
- What are the trade-offs of the direct-indexed id table?
- How does modify work, and why does increasing size lose priority?

## Extensions (do these yourself, they make the best interview stories)

1. **`std::map` baseline.** Implement the same interface with
   `std::map<Price, std::list<Order>>` and `std::unordered_map` for ids,
   run the same benchmark, and report the speedup. This is your headline
   resume number.
2. **Bitmap for best-price search.** Keep one bit per price level and use
   `__builtin_ctzll` / `__builtin_clzll` to find the next non-empty level
   in a few instructions, bounding the scan when the book is sparse.
3. **Fill-or-kill (FOK).** Check available liquidity up to the limit
   price before matching; reject entirely if insufficient.
4. **ITCH replay.** Parse a NASDAQ TotalView-ITCH 5.0 sample file and
   rebuild the real book from exchange data.
5. **`rdtsc` timing.** Replace `steady_clock` with `rdtscp` for lower
   overhead per sample; calibrate cycles to nanoseconds.
6. **Threaded pipeline.** Feed orders from a producer thread through your
   own lock-free SPSC ring buffer, with both threads pinned to cores.
7. **`perf` analysis.** Run `perf stat -e cache-misses,branch-misses` and
   use the results to justify a layout change.

## Project layout

```
include/lob/types.hpp         Order, Trade, enums
include/lob/object_pool.hpp   preallocated pool
include/lob/order_book.hpp    order book + matching engine (header-only)
tests/test_order_book.cpp     unit tests
bench/bench_order_book.cpp    throughput and latency benchmark
examples/demo.cpp             walkthrough
```
