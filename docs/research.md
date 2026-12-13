# Matching rules and evidence

## What should the engine guarantee?

**Price priority and quantity.** [CME Globex's FIFO examples](https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457218521/CME%2BGlobex%2BMatching%2BAlgorithm%2BSteps)
describe loss of priority on a size increase or price change and how
a refreshed display quantity returns to the tail. This simulator adopts
those priority rules. Its peak refresh can repeat within one aggressive
order. Exchange-specific refresh timing, account changes and alternative
allocation algorithms are outside the model.

[Moallemi and Yuan](https://moallemi.com/ciamac/papers/queue-value-2016.pdf)
([SSRN 2996221](https://papers.ssrn.com/sol3/papers.cfm?abstract_id=2996221))
explain how queue position affects execution and adverse selection.
An aggregate trade count cannot tell whether the right order traded.
The [continuous test](../tests/test_matching.py) checks both order IDs,
price and quantity on each trade, plus three levels after each message.
It uses a stable price sort on a Python dictionary in insertion order.
The C++ books use indexed, linked queues.

**Uniform auction pricing.** [Muni Toke](https://arxiv.org/abs/1407.4512)
and [Derksen, Kleijn and de Vilder](https://arxiv.org/abs/1904.07583)
distinguish the volume that can trade from the possible clearing prices.
[Salek, Challet and Muni Toke, definitions 2–3](https://arxiv.org/pdf/2301.05677)
describe a reference-price tie-break for their Euronext setting. The
[NYSE auction glossary](https://www.nyse.com/trade/auctions) also specifies
venue-specific constraints including price collars. Our [reflection
experiment](auctions.md) isolates the effect of this simulator's existing
higher-price convention. It does not claim to reproduce either venue.

**Independent verification.** [Garg et al., sections 5–6](https://arxiv.org/pdf/2410.18751)
separate uniform price, maximum volume at that price and fair allocation.
The [auction checker](../tests/test_auction.cpp) verifies these separately
using the simulator's own refresh policy. The paper's formal results have
assumptions about the orders and their priorities. A refreshed iceberg
has a new queue position, so its allocation is checked directly here.

## What can a replay establish?

[Nasdaq TotalView-ITCH, sections 1.4–1.5](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf)
separates changes to visible orders from reports of non-displayed trades.
The [LOBSTER report](https://php.lobsterdata.com/info/docs/LobsterReport.pdf)
and [file specification](https://php.lobsterdata.com/info/DataStructure.php)
explain how a message corresponds to a change in displayed depth.
The [converter](../scripts/convert_lobster_to_engine.py) reduces the
identified maker's size for a visible execution. Thus the regression checks
depth. It cannot establish an incoming aggressor's full order, reconstruct
hidden queues or validate hypothetical fills.

[Erik Rigtorp](https://rigtorp.se/2013/06/08/estimating-order-queue-position.html)
describes the ambiguity of cancellations ahead of a resting order when
only aggregate depth is observable. Keep observed executions, estimated
queue changes and simulator-generated fills separate in any strategy study.

## Which performance claims survive?

[Abseil's microbenchmark guide](https://abseil.io/fast/75) explains how
input distributions and dependencies can change the work being timed.
[Brendan Gregg](https://www.brendangregg.com/activebenchmarking.html)
recommends finding what actually limits a benchmark. We separated
auction close, failed and filled orders, and price insertion and removal.
A [mixed-workload control](../results/scaling.md) measures the cost to other
paths. These measurements use one host. No hardware-counter explanation
or platform-independent ranking is inferred.

## The next experiment needs data

1. **Validate a historical book.** Start with an ordered message stream
   from an empty book and independent reference depth. Stop at the first
   mismatched price or size. Record coverage by message type. The included
   LOBSTER fixture is synthetic. The 500,000-message replay is synthetic too.
2. **Test the traffic generator.** [Huang, Lehalle and Rosenbaum, section 2.3](https://arxiv.org/pdf/1312.0563)
   model order arrivals, cancellations and executions conditional on queue
   size. Estimate these rates from event counts divided by time spent in
   each state. Freeze the rates, then compare spread, depth and waiting
   times on future sessions with the current fixed-probability generator.
   [Vyetrenko et al.](https://arxiv.org/abs/1912.04941) give further checks
   for market simulations. The current replay clock rounds to seconds,
   so retain source timestamps before analyzing short intervals.
3. **Check an economic observable.** Following
   [Cont, Kukanov and Stoikov](https://arxiv.org/abs/1011.6402), measure
   the relationship between changes at the best quotes and midpoint
   changes across depth bands. This flow measure differs from the auction's
   point-in-time excess demand. For a study where other participants react
   to a new order, [ABIDES](https://arxiv.org/abs/1904.12066) provides
   an example of explicit message timing and agent interaction.
