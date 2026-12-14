# Where does replay spend time?

Measure before changing storage. The [existing benchmark](../results/latency.md)
times direct book operations and excludes parsing and delivery. The
[205.26 ns trial](../results/scaling.md) used a wide ladder with adjacent
active ticks. It does not identify a cause.

## First experiment

1. Keep the input, backend, compiler, core placement and output settings
   fixed. Compare short and long owners on the same events. Use both
   human and compact messages. Record input checksums and build revision.
2. Count allocation and release calls and requested bytes separately for
   parsing, moving into and out of a preallocated ring, matching and CSV
   output. Attribute each to the originating and releasing thread. Include
   destruction, queue draining and dropped records. Run timing separately.
3. Time scheduled arrival, admission, service start and completion under
   several offered rates. Report achieved rate, drops, backlog and p50,
   p99 and p99.9 latency. Batch averages measure throughput. They cannot
   establish per-event tail latency.
4. Repeat on the same host with randomized treatment order and report
   spread across trials. Use hardware counters where available to test a
   specific explanation for any change. Keep unmeasured causes open.

## Conditions for changing the engine

Change one component at a time. Compare maker IDs, prices, quantities,
rejections and restored state on identical input. Include pegs with IDs
9 and 3 arriving in that order and moving to the same price. A timing
gain with a changed fill sequence fails the comparison. A later external
benchmark must first establish matching semantics on the common subset.
