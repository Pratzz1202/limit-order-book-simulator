# Heap allocations during order replacement

## Current implementation

The [order ID index](../include/domain/orderbook.h) uses an open-addressed
table. Each entry maps an ID to an order slot. Deleting an ID shifts
entries back to keep lookups valid. There is no heap node per entry.

The [one-price benchmark](../bench/latency.cpp) starts with 65,536 live
orders. After one warmup pass, it runs **131,072 cancel-and-reinsert pairs**
in shuffled ID order. The C++ allocation counter recorded **zero heap
requests** in that loop on [revision 4f055b3](https://github.com/Pratzz1202/limit-order-book-simulator/commit/4f055b3f6348907ee82aa0f53129c481940d032b),
both with and without an explicit reservation. Both tables had reached the
required capacity before measurement.

Run the [Release build](../README.md#run-a-trade) first. The two rows
differ in the `reserved` field. Compare `setup_bytes` and `allocations`
separately.

```sh
./build/orderbook_latency_bench | grep -E '^live,|^65536,cancel_add,shuffled,'
```

The test reuses existing IDs at one price. A growing table, a new owner
or an expiring order can still allocate.

## Historical comparison of pooled and unpooled nodes

The earlier index allocated a node on each insert. Revision `685aa60`
reduced the stored value to the slot number and reused nodes through a
single-writer memory pool on reserved books. The following timings and
allocation counts apply only to the two revisions listed below.

Each row reports the median of seven trial means and the median of
seven within-trial percentiles, in nanoseconds. Each trial has 131,072
samples after one warmup pass over the live orders. A pair of operations
is one sample. Baseline is revision
[`12cfdd7`](https://github.com/Pratzz1202/limit-order-book-simulator/commit/12cfdd794762ee0ea4909484d996ed417e3652b9);
updated revision is
[`685aa60`](https://github.com/Pratzz1202/limit-order-book-simulator/commit/685aa602bd4542fd67cd12c789e192643c2463fd).
[All trials](latency.csv) include maximums and the unreserved control
(measured for `Work::Replace` with shuffled IDs only). Note that `reduce`
times one operation per sample while `cancel_add` and `fill_add` time two
operations per sample.

| 65,536 preallocated orders | Mean before → after | p99 before → after | p99.9 before → after |
| --- | ---: | ---: | ---: |
| Cancel and re-add, sequential IDs | 59.2 → 45.3 | 84 → 84 | 167 → 125 |
| Cancel and re-add, shuffled IDs | 89.6 → 70.4 | 167 → 125 | 250 → 208 |
| Fill and replenish the front | 72.0 → 57.2 | 125 → 84 | 167 → 125 |
| Reduce size, shuffled IDs | 19.7 → 22.3 | 42 → 42 | 83 → 84 |

**The cost depends on the workload.** Shuffled reductions got slower.
Without preallocation, shuffled cancel and re-add averaged 89.0 → 89.5 ns.
The small unreserved case went from 53.5 to 58.7 ns. For a 256-order
reserved book the requested setup bytes rose from 32,376 to 91,200.
At 65,536 they fell from 7,670,200 to 7,086,952. These are cumulative
allocation requests during setup. They exclude stack storage and do
not measure peak resident memory. Pool storage can persist for the
book's lifetime.

In each reserved cancel/add and fill/add trial, 131,072 heap requests
became zero after warmup. Reductions already needed zero. In those builds,
unreserved cancel/add still allocated on every insert. The counts cover
the C++ allocation functions in the [driver](../bench/latency.cpp).

## Reproduce the historical comparison

Use a checkout of `685aa60` that also contains `12cfdd7` in its history.
The script compares the baseline with the working tree, so running it
on a newer checkout measures a different implementation.

```sh
mkdir -p build
CXX=clang++ python3 scripts/measure_latency.py > build/latency.csv
```

The [script](../scripts/measure_latency.py) compiles the same driver
twice with C++20, `-O3 -DNDEBUG` and alternates execution order. This
run used Apple Clang 21 on Apple M3 (arm64 macOS 26.4.1). Setup and allocation counts
come from a separate pass. Timing includes two steady-clock reads and
the allocator hooks with counting disabled. Measured times are quantized
in roughly 42 ns steps. A reported zero for a fast operation means the
clock did not advance. Treat one-step percentile differences cautiously.

The one-price ladder isolates order access from price insertion.
Changing the working set and traversal order tests locality sensitivity,
following [Abseil's benchmark guidance](https://abseil.io/fast/75).
Shuffling changes both hash and slot access. No hardware cache misses
were measured. See [price-level scaling](scaling.md) for wider books.
