# Which cancellations advance a resting order?

On July 30, 2019, squared queue sizes gave the smallest mean absolute
position error among four weighting rules for both stocks. We froze
that choice per stock. Across the next four [Nasdaq BX samples](bx.md)
it beat linear weighting five times, lost once and tied twice.
Neither rule won against both extreme assumptions on any later stock-day.

Each cell gives mean absolute error in shares ahead, measured after
another order cancels. The last two columns remove shares from the
front or back first. They are fixed controls. Choosing the better one
after seeing the day would use future information.

| Date | Stock | Measurements | Linear | Square | Front first | Back first |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 2019-08-30 | AAPL | 3,531 | 147.43 | 82.69 | 165.52 | 35.25 |
| 2019-08-30 | GOOG | 442 | 13.61 | 12.84 | 15.12 | 9.63 |
| 2019-10-30 | AAPL | 259 | 7.00 | 7.54 | 9.87 | 0.004 |
| 2019-10-30 | GOOG | 41 | 1.31 | 1.29 | 0.02 | 2.59 |
| 2019-12-30 | AAPL | 2,899 | 7.45 | 6.92 | 3.46 | 10.82 |
| 2019-12-30 | GOOG | 17 | 0 | 0 | 0 | 0 |
| 2020-01-30 | AAPL | 423 | 2.69 | 2.08 | 3.06 | 1.13 |
| 2020-01-30 | GOOG | 37 | 0 | 0 | 0 | 0 |

The two all-zero GOOG rows provide no evidence for choosing between
models. They contain only 54 measurements. Overlapping joins can share
the same cancellation, and both symbols share dates. These are four
evaluation dates, not eight independent trials.

## Reproduce

Use the five compressed files from the [BX rate study](bx.md), in date
order. The [output](../results/bx-queue.json) includes SHA-256 digests,
terminal counts, the two bounds and all four weighting rules.

```sh
python3 scripts/bx_queue.py data/*.BX_ITCH_50.gz
```

The [reader](../scripts/bx_rates.py) builds displayed depth from the start
of each file. Apply the [same tracker](queues.md) between 09:30:10
inclusive and 15:59:50 exclusive, Eastern. A replacement removes the old
reference, then adds the new one. Orders open at the cutoff are censored.
Unlike the ten-level sample, the reader retains orders away from the best
across all visible levels. The score measures queue position on observed
updates. It cannot establish the fills or profit of a hypothetical strategy.
