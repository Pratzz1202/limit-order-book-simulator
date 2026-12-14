# Checking ten levels against historical quotes

Can a book initialized partway through trading reproduce the next quote?
The [checker](../tools/lobster_depth.cpp) matched every observable price
and size in two [LOBSTER samples](https://php.lobsterdata.com/info/DataSamples.php)
from June 21, 2012. Each backend produced the same counts.

| Symbol | Input rows | Transitions | Levels checked | Newly visible levels imported | Mismatches |
| --- | ---: | ---: | ---: | ---: | ---: |
| [GOOG](../results/goog.json) | 147,916 | 147,915 | 2,913,849 | 44,451 | 0 |
| [AAPL](../results/aapl.json) | 400,391 | 400,390 | 7,903,238 | 104,562 | 0 |

## What counts as a check?

[Each row](https://php.lobsterdata.com/info/DataStructure.php) shows the
book **after** its message. The first GOOG message executes four shares
against a resting order. Starting from an empty book would lose that order.
Row one seeds ten asks and ten bids. It earns no comparisons.

The checker keeps one aggregate order per displayed price. It applies
each subsequent message to the C++ book and compares the resulting
prices and sizes in order. Hidden executions must leave the display
unchanged. A new price can push the tenth level out of view.

If a price disappears, the old eleventh level becomes visible. The
checker compares the 19 known levels, requires the new tenth price to
lie beyond the old boundary, then imports it for future updates. Its
price and size earn no credit on that row. For GOOG this gives
`20 × 147,915 − 44,451 = 2,913,849` comparisons.

This tests aggregate updates, ordering and quote output. The exchange
order IDs cannot recover all the queues from this window. The separate
[matching test](../tests/test_matching.py) checks fill IDs and FIFO on
a stream with known order history.

## Does order flow predict the next ten seconds?

The lagged fit also lost to a constant forecast of the morning mean
midpoint change. Relative to that forecast, squared error increased by
0.154% for AAPL and 0.424% for GOOG. The table below uses zero as the
forecast for every test interval.

No improvement over predicting zero midpoint change in either sample.
The same flow explained part of the move **within** its own interval.

| Flow used for each ten-second move | GOOG error reduction | AAPL error reduction |
| --- | ---: | ---: |
| Same interval, all updates | 27.91% | 48.10% |
| Same interval, excluding changes to either best price | 14.68% | 11.32% |
| Previous interval, all updates | −0.33% | −0.02% |

[Cont, Kukanov and Stoikov, equations 1–4 and footnote 3](https://arxiv.org/pdf/1011.6402)
explain why price changes can enter both sides of the regression.
At an unchanged bid, count the change in displayed shares. At a better
bid, count the new size. At a worse bid, subtract the old size. Subtract
the corresponding ask contribution to get order flow imbalance. The
second row drops price-changing events from the flow but retains
their price changes in the midpoint return.

For each stock and row, fit a line with an intercept from 09:30:10 to
13:00 Eastern and freeze it. Score from 13:00 to 15:59:50. Intervals
include the start and exclude the end. Empty bins stay in the sample.
There are 1,259 training and 1,079 test bins. Lagging drops the first
target in each period so no pair spans the split. Error reduction is
one minus the sum of squared residuals divided by the sum of squared
midpoint changes. This compares the fitted line to a forecast of zero
change. A negative value means the fit produced more error.

## Does the queue size improve event rates?

Only visible executions improved on both stocks. That result was less
consistent in the [later-day BX test](bx.md).

| Event at the existing best price | GOOG score gain | AAPL score gain |
| --- | ---: | ---: |
| Add | −0.00090 | −0.01177 |
| Cancel or delete | +0.00446 | −0.01468 |
| Visible execution | +0.01741 | +0.01698 |

[Cont and de Larrard](https://arxiv.org/pdf/1104.4596) use independent
Poisson arrivals at the best quotes. [Huang, Lehalle and Rosenbaum,
section 2.3](https://arxiv.org/pdf/1312.0563) estimate intensities using
queue sizes before each event and time spent in each state. Here the
best quote moves and the bands use raw shares, so this is a simpler test.

For each event type, compare one morning rate to three morning rates
for queues of 1–100, 101–300 and over 300 shares. Count events at the
previous best price on their own side. Exclude price improvements, deeper
updates and hidden executions from those counts. Divide by time spent
in each band, pooling bid and ask. A second on both sides contributes
two seconds. Tied timestamps preserve file order and add zero time.

The table gives the afternoon Poisson log score gain in nats per event.
Each band contributes `count × log(rate / flat) − seconds × (rate − flat)`.
Sum across bands and divide by the total event count. Positive favors
the three rates. Use this as a comparison on one day. Tied events and
time-varying activity limit the independent arrival assumption.

## Reproduce

Build from the [repository root](../README.md). Extract the June 21
ten-level sample into `data/`. Replace GOOG with AAPL for the other run.

```sh
prefix=data/GOOG_2012-06-21_34200000_57600000
m="${prefix}_message_10.csv"
b="${prefix}_orderbook_10.csv"
./build/lobster_depth "$m" "$b" map
./build/lobster_depth "$m" "$b" flat
./build/lobster_depth "$m" "$b" ladder 5000000 7000000
python3 scripts/measure_flow.py "$m" "$b"
```

The [analysis](../scripts/measure_flow.py) runs the map check first.
The JSON files above record SHA-256 digests in message and book order,
input counts, exposure in nanoseconds, fitted rates and coefficients.
GOOG came directly from LOBSTER. AAPL came from a
[mirror](https://github.com/FSUHeting/DL_LOB_Trading_and_MidPirce_Movement/tree/master/data).
Its two files matched the mirror's Git blob hashes. The original AAPL
archive was unavailable for a byte comparison.

Inputs must have ten occupied levels per side, an uncrossed book,
positive prices and aggregate sizes that fit signed 32-bit integers,
and events of types 1–5. This replay assumes visible executions occur
at the best price on the resting side. All 31,422 visible executions
after the two seed rows met that condition. Prices are in ten-thousandths of a dollar.
The checker retains nanosecond timestamps and stops on the first
mismatch. [Regression cases](../tests/test_depth.py) include corrupt
prices and quantities, lost rows and a changed imported level.
