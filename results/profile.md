# Matching loop counters and replay stress

A ladder used the fewest instructions and cycles in the two tested
workloads. Each had 1,001 possible prices. Wider or sparse price ranges
can reverse the memory tradeoff because the ladder reserves both sides
across the whole interval.

| Workload | Backend | Instructions/op | Cycles/op | Mean ns/op | p99 ns |
| --- | --- | ---: | ---: | ---: | ---: |
| [Shallow](shallow-counters.csv) | Map | 1,387 | 458 | 134.4 | 250 |
| Shallow | Flat | 1,111 | 353 | 98.6 | 187.5 |
| Shallow | Ladder | 1,083 | 299 | 84.4 | 166.5 |
| [Deep](deep-counters.csv) | Map | 1,504 | 579 | 155.2 | 396 |
| Deep | Flat | 1,652 | 564 | 153.4 | 458.5 |
| Deep | Ladder | 1,164 | 360 | 96.6 | 312.5 |

Each cell is the median of six runs, rotating which backend goes first.
Each run had 200,000 warmup operations followed by 1,500,000 measured
operations. These are repeated trials of the same seeded input. All
backends agreed on trades, fills and live orders per workload. The
shallow run ended with 14 orders and the deep run with 199,999. The
workloads differ in message mix as well as depth.

The [benchmark](../bench/bench_main.cpp) reads cumulative process counters
through macOS `proc_pid_rusage` immediately around the timed loop.
This run measured revision
[`bfec452`](https://github.com/Pratzz1202/limit-order-book-simulator/commit/bfec4529f2a0499569825c4a9955760dd4a88719)
using Apple Clang 21 on Apple M3 (arm64 macOS 26.4.1) in Release mode with a
200,000-order pool (`--order-pool-mb 0 --order-pool-orders 200000`, unlike the
128 MiB pool in [README](README.md)). Counts
include candidate selection, clocks, sample collection and capacity
eviction. Individual latency samples exclude selection and eviction.
Operation generation, the final invariant check and percentile sorting
are outside both measurements. No cache misses were measured. The host
clock advances in roughly 42 ns steps. Sub-step differences in tail
percentiles deserve caution.

```sh
python3 scripts/bench_compare.py --events 1500000 --warmup 200000 --runs 6 \
  --order-pool-mb 0 --order-pool-orders 200000 --csv build/shallow.csv
python3 scripts/bench_compare.py --events 1500000 --warmup 200000 --runs 6 \
  --order-pool-mb 0 --order-pool-orders 200000 --cancel-pct 0.02 \
  --modify-pct 0.03 --aggressive-pct 0.02 --csv build/deep.csv
```

Counter fields stay empty when the API is unavailable, including GCC
builds. On Linux, [perf](../scripts/profile_perf.sh) measures the
whole process, so its totals have different boundaries.

## Extended replay

```sh
python3 tests/test_replay.py ./build/orderbook_simulator ./build/orderbook_gen 2000000
```

The [test](../tests/test_replay.py) adds a malformed line and a final
fill-or-kill request to two million generated messages. All three
backends and a four-worker run produced byte-identical trades, quotes
and events after merging. Each produced 643,285 trades, 603,846 quote
rows and 2,000,003 event rows. The balance check traced 64,057 rejected
cancels and 50,914 rejected modifications to previously filled orders.
No queue drops occurred. Timing rows were checked for count and width
only. With three symbols one worker was idle. This tests output
equivalence, not four-worker scaling.
