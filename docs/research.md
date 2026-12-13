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
paths. [Hardware counters](../results/profile.md) cover the matching
loop on one host. The ranking can change with hardware and workload.

## What the historical samples show

The [ten-level replay](historical.md) separates comparisons from levels
that entered the observable window. On both stocks, order flow captured
part of the same ten-second price move. Using the previous interval's
flow failed to improve on predicting no change.

Queue size improved afternoon execution scores on that day. The
[follow-up on Nasdaq BX](bx.md) uses the pre-event queue and exposure
time from the [queue-reactive model](https://arxiv.org/pdf/1312.0563).
The benefit varied across dates. The [59-session test](sessions.md)
measures aggregate trade arrivals. The [queue study](queues.md)
records conflicts between observed IDs and FIFO.

The [quote generator](quote-flow.md) tracks spread, depth and waiting
times alongside execution frequency. [Vyetrenko et al.](https://arxiv.org/abs/1912.04941)
motivate checking multiple properties. Updating execution odds improved
one measure while worsening others. Studying how participants respond to
a new order would need explicit message timing and interaction, as in
[ABIDES](https://arxiv.org/abs/1904.12066).
