# Do execution rates by queue size transfer to later days?

**AAPL improved on one of four later dates.** The three queue bands that
helped within a [single LOBSTER session](historical.md) lost to a constant
rate on three Nasdaq BX dates. GOOG had no July executions above 300
shares, so the same three-band comparison is unscored. Merging the upper
bands gave GOOG three wins and AAPL one.

Fit once on July 30, 2019. Score each stock against its own July constant
rate. Positive log score gains favor conditioning on queue size. Units are
nats per execution. All [counts, exposures and file hashes](../results/bx-rates.json)
come from five [Nasdaq BX files](https://emi.nasdaq.com/ITCH/Nasdaq%20BX%20ITCH/).

| Date | AAPL executions | AAPL 3 bands | AAPL 2 bands | GOOG executions | GOOG 2 bands |
| --- | ---: | ---: | ---: | ---: | ---: |
| 2019-08-30 | 3,390 | +0.086 | +0.074 | 99 | +0.750 |
| 2019-10-30 | 1,589 | −0.319 | −0.288 | 142 | +0.076 |
| 2019-12-30 | 1,427 | −0.641 | −0.580 | 70 | −0.379 |
| 2020-01-30 | 2,129 | −0.568 | −0.317 | 138 | +0.090 |

## Where the estimate went wrong

On December 30 AAPL had 1,427 executions. July's constant rate implied
2,156. Applying July's three rates to December's observed time in each
queue band implied 3,141. The model also put too much weight on large
queues. Even after accounting for the total count, the allocation across
bands lost 0.327 nats per event. A single daily multiplier cannot fix both
errors.

The [log score](historical.md#does-the-queue-size-improve-event-rates)
splits into two parts. For observed count `N` and integrated counts `M`
(queue model) and `F` (constant), the total-count contribution per event is
`log(M/F) − (M − F)/N`. The remainder measures the allocation across bands.
This decomposition is a diagnostic. Both models use realized time at the
best quotes. Neither forecasts the full day's queue path at the open.

## What was counted

- Follow the [BX ITCH 5.0 specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/BXTVITCHSpecification.pdf),
  sections 4.3–4.5. Use directory messages to resolve stock locates.
  Apply adds, cancellations, deletes, executions and replacements by
  reference number, starting before the open. A replacement inherits its
  side and changes its reference.
- Count each E or C message against displayed liquidity at the previous
  best price on its side. Use the resting price even when C reports
  another execution price. Exclude non-displayed trade prints. Measure
  book changes, so a later broken trade does not restore an order.
- Pool bid and ask exposure from 09:30:10 to 15:59:50 Eastern, excluding
  the end. Empty sides contribute no exposure. The three bands are
  1–100, 101–300 and over 300 shares. The two-band sensitivity check
  pools everything over 100. It was added after observing sparse July
  counts. No smoothing or later refitting is used.
- [Huang, Lehalle and Rosenbaum](https://arxiv.org/pdf/1312.0563)
  motivate measuring execution intensity against time in the pre-event
  queue state. These are coarse bands at a moving best price. The sample
  spans one venue, two stocks and four later dates. The results say
  little about a specific order's chance of filling.

## Reproduce

Download about 2.36 GB into the ignored data directory. Python 3.9+
reads the compressed files directly. Dates come from the archive names.

```sh
base='https://emi.nasdaq.com/ITCH/Nasdaq%20BX%20ITCH'
for date in 20190730 20190830 20191030 20191230 20200130; do
  file="$date.BX_ITCH_50.gz"
  curl -fL "$base/$file" -o "data/$file" || exit 1
done
python3 scripts/bx_rates.py data/20190730.BX_ITCH_50.gz \
  data/20190830.BX_ITCH_50.gz data/20191030.BX_ITCH_50.gz \
  data/20191230.BX_ITCH_50.gz data/20200130.BX_ITCH_50.gz
```
