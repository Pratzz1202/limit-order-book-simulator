# Price-level storage benchmarks

These measurements are from [05e1fd0](https://github.com/Pratzz1202/limit-order-book-simulator/commit/05e1fd0a42dd2024aea9dfcc1c08a5dac7cbf079).
See the [paired measurements](scaling.md) for the updated engine.
Note that the 8-column CSVs linked below predate the `p99_ns`, `p999_ns`,
`instructions`, and `cycles` columns now emitted by
`scripts/bench_compare.py` at `HEAD`.

The ladder was fastest in both runs. It reserves a slot for every tick
in a fixed price interval. Here that interval has only 1,001 ticks. A
wider range or finer tick size increases its memory cost, and out-of-range
prices are rejected. The map and flat backends support prices outside a
predefined interval.

| Backend | Shallow book, median M ops/s | Mean ns/op across trials, min–max | Deep book, median M ops/s | Mean ns/op across trials, min–max |
| --- | ---: | ---: | ---: | ---: |
| Map | 7.74 | 123.3–134.8 | 7.09 | 140.2–155.1 |
| Flat | 9.51 | 103.3–108.9 | 7.34 | 132.7–143.8 |
| Ladder | 11.05 | 89.0–92.9 | 11.24 | 85.8–97.0 |

Each trial warms up with 200,000 operations, then times 1,000,000 on
one thread. Five interleaved trials per backend ran on ARM64 macOS 26.4.1
using Apple Clang 21 in Release mode. Ranges show variation between
trial averages, not per-order latency percentiles.

| Raw measurements | Cancel | Modify | Adds targeting opposite best | Trades during timed run | Final resting orders |
| --- | ---: | ---: | ---: | ---: | ---: |
| [Shallow](backend_comparison.csv) | 20% | 10% | 20% | 497,749 | 7 |
| [Deep](deep_book.csv) | 2% | 3% | 2% | 756,919 | 197,198 |

The [benchmark](../bench/bench_main.cpp) draws both sides from $95 to
$105 with one-cent ticks, quantities from 1 to 100, and seed 42. A random
price can cross the spread even when the order does not target the best
opposite price. Cancel and modify probabilities are targets. When no live
order remains the engine gets an add instead. Both order mix and depth
change between the two runs, so the difference cannot be attributed to
depth alone.

The timed loop includes finding a live order, maintaining candidate IDs,
two clock reads per operation and collecting samples. It excludes generating
the input, parsing text, writing files and network traffic. The benchmark
checks trade, fill and final order counts across backends. A separate
[replay test](../tests/test_replay.py) compares complete outputs.

## Reproduce from the repository root

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
python3 scripts/bench_compare.py --events 1000000 --warmup 200000 --runs 5 \
  --csv build/shallow.csv
python3 scripts/bench_compare.py --events 1000000 --warmup 200000 --runs 5 \
  --cancel-pct 0.02 --modify-pct 0.03 --aggressive-pct 0.02 --csv build/deep.csv
```

The comparison uses a 128 MiB order pool and a 200,000-order cap.
Random distributions can differ between standard library implementations.
Compare backends built with the same toolchain.
