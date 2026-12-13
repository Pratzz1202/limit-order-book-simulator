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
in training and 26.1% in evaluation. The queue model produced 17.3%.
For GOOG the corresponding figures were 12.9%, 21.7% and 12.6%.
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
