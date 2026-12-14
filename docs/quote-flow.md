# Does queue size help generate realistic best quotes?

It helped reproduce the distribution of displayed sizes on both stocks.
The improvement did not carry over consistently to spreads or waiting
times. Both models generated too few executions relative to other
changes at the best quotes.

## Results on June 21, 2012

The table shows median distribution errors over five seeds. A lower
number means a closer fit to the afternoon observations.

| Stock | Model | Spread (cents) | Size per side (shares) | Time between changes (ms) |
| --- | --- | ---: | ---: | ---: |
| [AAPL](../results/aapl-flow.json) | Spread | 4.25 | 37.44 | 18.47 |
| AAPL | Spread and queues | 4.07 | 23.54 | 17.39 |
| [GOOG](../results/goog-flow.json) | Spread | 8.01 | 46.27 | 61.40 |
| GOOG | Spread and queues | 8.15 | 35.29 | 62.74 |

Queue conditioning reduced size error in all ten paired comparisons.
The measurements use the area between the empirical cumulative
distributions (Wasserstein distance in one dimension). For example,
if every spread were one cent wider than observed, the distance would
be one cent. Spread and size are weighted by elapsed time, pooling bid
and ask for size. Each gap between consecutive changes counts once,
including gaps of zero.

**What the models missed.** Among changes after the opening observation
in each window, visible executions accounted for 18.5% of AAPL changes
in training and 26.1% in evaluation. The queue model produced a 5-seed median of
17.3%. For GOOG the corresponding figures were 12.9%, 21.7% and 12.6% (median).
The original morning and afternoon distributions also differed. On
GOOG, using the morning size distribution directly gave an error of
29.08 shares, lower than either generator. A closer fit to one metric
does not validate fill probabilities.

## How a path is built

1. Verify the [paired files](historical.md#reproduce) against the C++
   book. Keep changes to either best price or size. Use 09:30:10 to
   13:00 Eastern for fitting and 13:00 to 15:59:50 for comparison.
   Each window includes its start, excludes its end and drops the
   interval entering the first observation.
2. Start at the first morning quote. Sample a morning transition with
   the same spread. The second model also matches both displayed sizes
   by band (1–100, 101–300 or over 300 shares). It falls back to spread
   alone if necessary. Neither stock required a fallback in these runs.
3. Take the waiting time, changed side, next spread, next size and
   execution flag together. Keep the opposite quote fixed. At an
   unchanged price, require the sampled change to retain its direction.
   Stop if no legal transition exists.
4. Represent each best price by one aggregate limit order. Resize it
   for a size change. To move a price, place the successor and remove
   the prior order by cancellation or market execution. These commands
   share a timestamp. An intermediate quote is bookkeeping.
5. Replay through the C++ simulator. Check every acknowledgement,
   every fill's price, quantity and IDs, and the final quote of every
   transition. All 400,000 transitions and 57,328 fills passed.

This is an empirical model of the **best bid and ask**. It does not
generate individual participants, deeper queues, hidden liquidity or
a response to a strategy. The five seeds change sampling noise. They
share one historical session and therefore provide no extra trading dates.

## Reproduce

Use the two CSV paths from the [historical study](historical.md#reproduce).
The optional output saves the verified queue model's seed 42 path to a
new file. The report includes both models for every seed.

```sh
python3 scripts/quote_flow.py "$m" "$b" --events 20000 --out build/quotes-feed.txt
./build/orderbook_simulator build/quotes-feed.txt --check-invariants-every 1000
```

The [generator](../scripts/quote_flow.py) requires whole-cent best prices
and uses only the Python standard library. The separate `orderbook_gen`
remains the throughput stress workload.

## Does recent activity improve execution frequency?

Yes, with a cost. Updating execution odds reduced the mean absolute error
in the share of quote changes caused by visible executions. Simply carrying
forward the last observed share did better on this metric. That baseline
produces a number but cannot generate orders.

| Stock | Frozen generator | Updated odds | Previous share |
| --- | ---: | ---: | ---: |
| [AAPL](../results/aapl-calibration.json) | 6.43 pp | 4.92 pp | 3.63 pp |
| [GOOG](../results/goog-calibration.json) | 6.94 pp | 5.52 pp | 4.18 pp |

Each of six afternoon blocks has equal weight. Take the median share
over five paths in each block before computing absolute errors in
percentage points. Count every change timestamped in the block, including
the first. The last block ends at 15:59:50. The model missed the surge
in that block on both stocks. AAPL reached 34.79% against 18.53% generated.
GOOG reached 33.08% against 16.54%.

The [queue-reactive model](https://arxiv.org/pdf/1312.0563) motivates
conditioning on the book before an event. [Cont, Kukanov and Stoikov](https://arxiv.org/pdf/1011.6402)
use half-hour intervals for price impact. We borrow that interval length
for a separate experiment. The odds adjustment is our own heuristic.

1. Keep the morning transition pools fixed. At the start of each block
   compute execution odds (executions divided by other changes) in the
   **preceding** 30 minutes. Divide by morning odds. No observation from
   the block being scored enters this multiplier.
2. Weight each legal morning execution by that multiplier and each other
   legal change by one. Apply the same rule if the queue bands have no
   legal move and sampling falls back to spread alone. The frozen control
   keeps all weights at one.
3. Start with the last observed quote strictly before each block. Hold
   it from the block boundary until the first change. Stop each path
   before the next boundary, including the shorter 15:30–15:59:50 block.
   Count time spent in the initial and final states. Only complete
   intervals between changes enter the waiting-time comparison.
4. Divide fills by changes separately for each seed before taking the
   median. Counts vary by path. The engine verified 711,697 changes
   and 117,964 fills across both stocks. The fixed-count experiment
   above still starts from the first eligible morning quote, with its
   clock reset to 09:30:10. Its `--out` option requires a new file.


This is an **online** comparison following inspection of the original
one-day results. It measures execution share per change. The [BX study](bx.md)
measures executions per second of displayed liquidity. Neither statistic
is a strategy's fill probability.

Following [Vyetrenko et al.](https://arxiv.org/abs/1912.04941), check
other distributions too. On GOOG the mean spread error grew from
7.88 to 8.25 cents and size error from 42.60 to 46.71 shares. Wait error
fell from 182.28 to 174.41 ms. AAPL size error fell from 36.21 to 35.49 shares.
The adjustment remains optional.

```sh
python3 scripts/quote_flow.py "$m" "$b" --calibrate
```
