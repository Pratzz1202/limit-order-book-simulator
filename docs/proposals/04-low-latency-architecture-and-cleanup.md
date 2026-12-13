# Proposal 04: Zero-Allocation Hot Path, Data-Oriented Engine & Redundancy Cleanup

> **Roadmap Stage:** **Stage 1 Prerequisite** (§4 Redundancy Ledger + CMake packaging for **JOSS**) & **Stage 2 Primary Milestone — QD + Systems SWE** (**ACM/SPEC ICPE** target; executes immediately after PRs #1–#4).

## 1. Gap & Evidence in Current Codebase
Despite preallocating `OrderStore` slots (`--order-pool-orders`) and `idIndex_` PMR buckets, the runtime path still violates deterministic low-latency principles in six places:
1. **Cross-thread heap allocations on every message:** `EngineEvent` (`include/domain/engine_types.h:13-23`) and `Order` (`include/domain/order.h:56-80`) hold four `std::string` fields (`timestamp` duplicated on both `EngineEvent` and `Order`, plus `symbol` and `owner`), forcing producer allocation and consumer deallocation inside `SpscQueue<EngineEvent>`.
2. **Allocator-heavy parser:** `EventParser::parseTimeSeconds` (`src/feed/parser.cpp:58-66`) and `parseHumanLine` (`L117`) instantiate `std::istringstream` (locale overhead + heap buffer) per line, while `parseCompactCsvLine` (`L307`) allocates `std::vector<std::string>`.
3. **Hidden node allocations & pointer chasing in `OrderBook`:**
   - `idIndex_` uses `std::pmr::unordered_map<int, OrderIdx>` (linked-list bucket pointer chasing, which caused shuffled reductions in `results/latency.md:23` to regress from `19.7 -> 22.3 ns` even with pooled nodes).
   - `expiryQueue_` (`std::multimap<int64_t, int>`), `expiryIndex_` (`std::unordered_map`), `peggedIds_` (`std::set<int>`), and `reserves_` (`std::unordered_map`) still allocate via the global heap (`results/latency.md:37-39`).
4. **2 GiB upfront `LadderSide` vs sparse memory waste & 2-level scan:** `LadderSide` (`src/domain/orderbook.cpp:210-226`) allocates `LevelInfo` across all `maxPx - minPx + 1` ticks upfront (up to `2 * 64M * 16B = 2 GiB`) and uses a 2-level bitmap whose `summary_` vector requires up to 16,384-word linear scanning on maximally wide spans (`results/scaling.md:60` observed `205.26 ns` mean outlier on a 1M-tick ladder).
5. **Cross-core cache-line bouncing & hot-thread text formatting:** `SpscQueue` (`include/runtime/spsc_queue.h:25-51`) loads the peer's atomic `head_`/`tail_` on every operation; `CsvBookSink` (`src/io/csv_book_sink.cpp`) formats ASCII decimals synchronously inside `OrderBook::match()` instead of pushing binary records to `AsyncCsvWriter`; worker/I/O loops spin via `std::this_thread::yield()`.
6. **Measurement distortion (`bench/` & `lobtools.py`):** `bench/latency.cpp` and `bench/bench_main.cpp` time single operations in closed loops with ~42 ns `steady_clock` steps (`p50_ns = 0` artifacts in `results/latency.md:54`), and `LatencyDigest` (`scripts/lobtools.py:70-159`) collapses everything above `1 ms` to `self.max`.

## 2. Research & Systems Engineering Findings
1. **Data-Oriented C++ Matching Engines (David Gross, Optiver CppCon 2024; Carl Cook, CppCon 2017):**
   - Separate hot matching structures from cold telemetry (`stats_`, `trades_`, CSV formatting), eliminate `std::string` and heap syscalls on the hot path, and align producer/consumer state to `64B` cache lines.
   - Replace node-chasing `std::unordered_map` with open-addressing flat tables (SwissTable / Robin Hood / backward-shift linear probing with Fibonacci hashing) so `idIndex_` lookups and deletions stay in L1/L2 cache with zero linked-node dereferences.
2. **Wait-Free SPSC Queues with Shadow Cache Indices (Erik Rigtorp `SPSCQueue` & LMAX Disruptor):**
   - Store private `readIdxCache_` (producer-local) and `writeIdxCache_` (consumer-local) on separate cache lines, refreshing the atomic peer index only on `[[unlikely]]` cache wrap/empty/full conditions—eliminating per-message MESI cache-coherency traffic across cores.
   - Batch-consume available items up to a drain limit before publishing `readIdx_` once per batch.
3. **$O(1)$ Timer Expiry via Hierarchical Timing Wheels (Varghese & Lauck, 1987):**
   - Replace `std::multimap<int64_t, int>` (`O(log N)` heap-allocated red-black tree nodes) with a 2-level hierarchical timing wheel (`86,400` 1-second slots fit in ~`690 KB` for 1-day sessions, or 2 wheels of `256` slots = `4 KB` total) using intrusive `expiryNext`/`expiryPrev` indices inside `OrderStore`—giving $O(1)$ schedule, cancel, and second-tick expiry with **zero allocations**.
4. **Coordinated Omission & High-Dynamic-Range Latency Telemetry (Gil Tene):**
   - Closed-loop back-to-back loops hide stalling delays (Coordinated Omission). Both `bench/` and `sharded_runner.cpp` should support **open-loop scheduled arrivals** (`targetNs = t0 + i * intervalNs`, measuring `service_end - target_arrival`) and **HDR log-linear bucketing** across `1 ns .. 10 s` instead of `LatencyDigest`'s `1 ms` cliff.
   - Microbenchmarks below the `~42 ns` Apple Silicon `cntvct_el0` tick require batched `K`-op loops with compiler barriers (`DoNotOptimize` / `asm volatile("" : "+r,m"(val) : : "memory")`) rather than single-op `steady_clock` bracketing.

## 3. Proposed Technical Design

### A. Zero-Allocation Wire & Domain Representation
1. **Numeric Timestamps & Interned IDs:**
   - Replace `std::string timestamp` on `EngineEvent` and `Order` with `int64_t timestampNs` (nanoseconds since midnight; format `HH:MM:SS.nnnnnnnnn` only inside `CsvBookSink` / I/O worker).
   - Remove duplicated `Order::timestamp` completely (`EngineEvent` or ingress supplies `timestampNs`).
   - Intern `symbol` (`uint16_t symbolId`) and `owner` (`uint32_t ownerId`) at ingress (`FeedHandler`), shrinking `EngineEvent` from ~`160+` bytes of dynamic strings to a **64-byte trivially copyable POD struct** (`static_assert(std::is_trivially_copyable_v<EngineEvent>)`).
2. **Zero-Alloc `EventParser`:**
   - Rewrite `parseTimeSeconds` / `parseHumanLine` / `parseCompactCsvLine` over `std::string_view` cursors + `std::from_chars` + fixed-digit `HH:MM:SS[.nnnnnnnnn]` integer arithmetic (`0` `std::istringstream`, `0` `std::vector`, `0` `std::string` allocations per line).
   - Add `'M'/'L'` order-type token or field to compact CSV so `MARKET` orders work in compact CSV too (`src/feed/parser.cpp:376`).

### B. Deterministic Zero-Heap `OrderBook` Internals
1. **Open-Addressing `FlatIdMap` (`int -> OrderIdx`):**
   - Power-of-2 flat array `(key, idx)` with Fibonacci hash (`(uint32_t(k) * 2654435761u) >> shift`) and Robin Hood or backward-shift linear probing (no tombstones, preallocated once from `orderPoolOrders`, zero `std::pmr::unordered_map` node pointers).
2. **Intrusive Timing Wheel Expiry + Intrusive Peg Array:**
   - Store `expiryPrev`/`expiryNext` (`OrderIdx`) in `OrderStore` linked into a 2-level hierarchical timing wheel (`256 x 512` covering `131,072 s > 24 h`).
   - Replace `std::set<int> peggedIds_` with a dense `std::vector<OrderIdx>` + slot flag (`isPegged`), eliminating per-peg red-black tree allocations.
3. **Sparse Paged `LadderSide` + 3/4-Level 64-ary Bitmap:**
   - Organize `LadderSide` levels into fixed 64-tick pages (`std::vector<LevelPage*>` directory + preallocated or lazy `LevelPage` slabs) with a 3- or 4-level 64-ary occupancy tree (`64^4 = 16,777,216` ticks in 4 constant-depth levels), eliminating multi-gigabyte upfront allocation and long `summary_` scans.

### C. Rigtorp-Style `SpscQueue` & Binary POD Async Telemetry
1. Update `include/runtime/spsc_queue.h` and `include/io/async_writer.h` to hold `alignas(64) size_t headCache_` and `tailCache_` shadows, refreshing atomics only on cached boundary misses (`[[unlikely]]`).
2. Push fixed-size POD `TradeRecord` / `QuoteRecord` structs through the async ring buffer and move `appendPrice` / `appendFixed` formatting off the matching thread onto the I/O worker thread.

### D. Open-Loop Benchmark, HDR Histogram & Linux PMU Evaluation
1. Add `--arrival-rate` (open-loop Poisson/periodic schedule) to `bench/bench_main.cpp` to measure true service + queue latency free of Coordinated Omission.
2. Add batched micro-op timing (`K = 64` ops per bracket with compiler memory barriers) to `bench/latency.cpp` to resolve sub-42 ns operations on Apple M3.
3. Replace `LatencyDigest` (`1 ms` fixed array) in `scripts/lobtools.py` with base-2/sub-bucket HDR histogram bucketing up to `10 s`.
4. Add a reproducible Linux bare-metal benchmark runner (`isolcpus`, fixed CPU governor, transparent/explicit huge pages) capturing `perf_event` PMU counters (`IPC`, `L1-dcache-load-misses`, `LLC-load-misses`, `dTLB-load-misses`, `branch-misses`) and add an external baseline adapter (e.g., **Liquibook**) verified through the same deterministic parity oracle (`tests/test_replay.py`).

## 4. Redundancy & Bloat Removal Ledger (Post PRs #1–#4)
Once PRs #1–#4 are merged, clean up the remaining confirmed code redundancies in the same refactor or small cleanup commits:
1. **`src/domain/orderbook.cpp` (`L880-909` × 2 & `L1346-1360`):** Deduplicate the 3 identical copies of maker-fill / iceberg-refresh / unlink / free cleanup into a single `consumeOrFreeMaker(Side&, LevelInfo&, Price, OrderIdx)` helper, and inline redundant 2-line wrappers `linkAtTail`/`unlinkOrder` into `levelPushBack`/`levelRemove`.
2. **`src/domain/orderbook.cpp:528` & `src/app/engine.cpp:261`:** Stop calling `computePegPrice()` twice on every pegged `ADD`.
3. **`include/domain/orderbook.h:55-62` & `bench/bench_main.cpp:279`:** Expose `bestBidTicks()`/`bestAskTicks()` (`std::optional<BookLevel>`) and deprecate/remove the 6 redundant `double` + `int`/`int64_t` `bestBidAsk` overloads that force float round-trips.
4. **`tools/gen_synth_fast.cpp:34-43`:** Delete duplicated `decimalsFromTickScale` and reuse `decimalsForTickScale` from `include/domain/price_format.h`.
5. **`scripts/` plotting & benchmark runners:** Extract shared CLI/trial-rotation boilerplate between `scripts/bench_compare.py` and `scripts/measure_scaling.py` and plotting setup across `plot_price.py`, `plot_spread_hist.py`, and `latency_hist.py` into `scripts/lobtools.py`.
6. **Strict `-Wsign-conversion` cleanliness:** Convert `OrderStore` index parameters consistently so `-DORDERBOOK_STRICT_CONVERSIONS=ON` compiles cleanly under `-Werror` and can be enabled in CI.
7. **Stage 1 Packaging (JOSS readiness):** Add a clean CMake `install()` + `find_package(orderbook_simulator)` export target and minimal library usage example.

## 5. Falsifiable Acceptance Criteria
1. **Strict zero steady-state allocations (`bench/latency.cpp`):** Hooked `operator new` steady-state allocation count must equal **`0`** across *all* operations—including `OrderBook` with active `GTD`/`DAY` expiries, iceberg reserves, pegged orders, and unreserved-equivalent dynamic sizing within pool bounds.
2. **Parser & hot-path speedup (`ctest` + `bench`):**
   - `EventParser::parseLine` throughput on 2M mixed lines (`orderbook_gen`) must improve by $\ge 3\times$ over the `std::istringstream` baseline, with `0` heap allocations per compact CSV parse.
   - `FlatIdMap` + `OrderBook` shuffled `reduce` and `cancel_add` mean latency (`bench/latency.cpp`) must drop below `idIndex_` (`std::pmr::unordered_map`) baseline (`22.3 ns` / `70.4 ns` in `results/latency.md`) with zero regression in `test_replay.py` byte-for-byte parity.
   - `SpscQueue` cross-thread ping-pong throughput test (`tests/test_main.cpp`) must strictly exceed the uncached `SpscQueue` baseline.
3. **Strict conversion build:** `cmake -DORDERBOOK_WERROR=ON -DORDERBOOK_STRICT_CONVERSIONS=ON` builds cleanly with zero warnings across all targets.
4. **Bare-metal Linux PMU & External Baseline (`ICPE` bar):** On an isolated-core, fixed-frequency Linux host, report multi-trial confidence intervals for `p50`/`p99`/`p999` open-loop latency alongside `IPC`, `LLC-load-misses`, `dTLB-load-misses`, and `branch-misses` across empirical sparse/dense/burst workloads, demonstrating lower tail latency and LLC misses against both `HEAD` and **Liquibook** under identical parity oracle verification.
