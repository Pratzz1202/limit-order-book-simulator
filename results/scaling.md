# What changed the cost of matching?

The largest gains occurred when the engine could avoid a repeated search.
Small successful fills sometimes took longer. The original and updated
engines ran on the same Apple M3, macOS 26.4.1, Apple Clang 21, C++20
and `-O3`. The baseline is
[05e1fd0](https://github.com/Pratzz1202/limit-order-book-simulator/commit/05e1fd0a42dd2024aea9dfcc1c08a5dac7cbf079)
and the updated revision is
[3bfa8d4](https://github.com/Pratzz1202/limit-order-book-simulator/commit/3bfa8d487f805f983f9039eab392992c9f276f40).
All workloads are synthetic and single-threaded.

## Closing a call auction

Median microseconds per close. One unit rests on each side at each
price. Each cell shows baseline → updated.

| Distinct prices | Map | Sorted vector | Ladder |
| ---: | ---: | ---: | ---: |
| 31 | 4.73 → 2.12 | 2.45 → 1.74 | 3.73 → 1.37 |
| 255 | 234.03 → 17.48 | 66.85 → 16.92 | 221.38 → 8.11 |
| 2,047 | 17,527.66 → 182.19 | 3,404.92 → 560.31 | 13,734.48 → 82.27 |

The old price search traversed eligible queues at every candidate. The
[new search](../docs/auctions.md) sweeps cumulative quantities once.
This timing includes selecting the price, matching and removing orders.
Removing elements from the front of the sorted vector still moves later
elements. The measurement excludes building the book.

## Can a fill-or-kill order trade?

Each resting sell has four units and displays two. All orders share
one price. A request for one unit more than the available quantity must
leave the book unchanged. A request for the exact quantity must execute
two peaks per seller. Times below use the ladder.

| Sellers | Failed, ns per request | Filled, µs per request |
| ---: | ---: | ---: |
| 16 | 15.25 → 12.48 | 0.660 → 0.741 |
| 256 | 607.33 → 11.64 | 7.471 → 8.122 |
| 4,096 | 9,409.46 → 11.39 | 138.815 → 134.896 |

The feasibility check now looks up reserve by side and price. Failed
requests repeatedly touch the same warm level. These numbers exclude
risk checks and do not describe requests spanning many prices. A full
execution still processes every fill and maintains the index. With 16
sellers, full execution took 12% longer on the ladder and 28% longer on
the sorted vector in these runs.

## Is a wide ladder slower?

Hold 1,024 ask prices occupied. Cancel a seeded, uniformly chosen order
and restore it at the same price. The timed unit is this pair of actions.

| Allocated ticks | Spacing in ticks | Level storage, both sides | Median ns per pair, updated ladder |
| ---: | ---: | ---: | ---: |
| 1,024 | 1 | 32 KiB | 64.77 |
| 1,048,576 | 1 | 32 MiB | 65.55 |
| 1,048,576 | 1,024 | 32 MiB | 68.03 |

Widening the allocation increased memory by 1,024×. Most of that array
is untouched in the second row. This test found no speed crossover with
the map or sorted vector. It omits allocation time. The largest trial
mean for the second row was 205.26 ns. The median hides that outlier.

The level arrays use 16 bytes per tick per side on this build, verified
from the compiler's record layout. Adding an eight-byte reserve counter
directly to every level would add 16 MiB to the wide ladder. The chosen
index stores entries only for levels with hidden volume. These array
sizes exclude occupancy bitmaps, hash tables, orders and allocator overhead.

## Mixed traffic

The [existing benchmark](README.md) mixes adds, cancels and replacements.
The two mixes change depth and action probabilities together. Median
nanoseconds per operation across six trials, baseline → updated, were as
follows.

| Workload | Map | Sorted vector | Ladder |
| --- | ---: | ---: | ---: |
| Shallow | 128.68 → 130.15 | 106.38 → 108.03 | 91.70 → 93.67 |
| Deep | 144.78 → 143.02 | 133.99 → 134.87 | 86.88 → 89.13 |

Trade, fill and resting counts matched across both revisions and all
backends. Trial ranges overlap. The auction speedup does not generalize
to continuous matching.

## Reproduce

[Raw scaling trials](scaling.csv) · [Raw mixed trials](mixed.csv) ·
[Driver](../bench/scaling.cpp) · [Runner](../scripts/measure_scaling.py)

Run from a checkout containing the baseline commit (`3bfa8d4` for the exact
updated snapshot above; running at `HEAD` compares `05e1fd0` against `HEAD`).
The runner compiles
the same driver against both revisions. It alternates which version runs
first and rotates the backend order for the scaling tests. Each number
summarizes trial averages. No individual order percentile is inferred.

- Auctions have one warm-up close and 128, 16 or 2 measured closes per
  trial at the three sizes. Each close uses a newly built book.
- Failed orders have one warm-up attempt and 4,096 measured attempts.
  Successful orders have one warm-up sweep and 16 measured sweeps.
- Price removal and insertion use 10,000 warm-up pairs and 100,000
  measured pairs. Generation and post-run checks are outside the timer.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
python3 scripts/measure_scaling.py --trials 8 --out build/scaling.csv

# Mixed control with two separately built executables
base=05e1fd0a42dd2024aea9dfcc1c08a5dac7cbf079
old=$(mktemp -d)
git archive "$base" | tar -x -C "$old"
cmake -S "$old" -B "$old/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$old/build" --target orderbook_bench -j4
python3 scripts/measure_scaling.py --trials 6 --out build/mixed.csv \
  --mixed "$old/build/orderbook_bench" ./build/orderbook_bench
```
