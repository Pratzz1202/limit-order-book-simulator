# Do trading rates carry over to later dates?

**Time of day helped estimate when trades occurred.** On 39
held-out AAPL sessions, a fixed profile of trades per minute beat one
constant rate on every date. Removing the opening and closing half-hours
left 38 wins, with a smaller gain.

| Evaluation window, Eastern | Dates improved | Mean daily log score gain per trade |
| --- | ---: | ---: |
| 09:30–16:00 | 39 of 39 | 0.129804 |
| 10:00–15:30 | 38 of 39 | 0.037498 |

Use the first 20 complete dates, April 20 through May 17, 2021, to
estimate the mean count for each minute. Compare with a constant equal
to the mean over the same training window. Freeze both through July 13.
For each test day sum `count × log(profile / constant) − (profile − constant)`
over minutes, then divide by the day's trades. Each day has equal weight
in the table. The shorter window is a follow-up sensitivity check.

The [data](https://github.com/henrygilbert22/CS6381-FINAL/blob/9855264062c82d5314c70ca1c46ae52b6726122f/data/AAPL.csv)
are third-party minute bars. The 59 complete dates contain 32,300,208
reported trades. The script uses timestamps and trade counts only.
These counts do not identify the venue, the resting side, displayed
queue size, or individual fills. Dates are disjoint, but daily
observations can be correlated. The flat rate is the mean of the fitted minute rates,
so the two forecasts have equal totals. The per-trade gain measures
intraday shape. Scaling every count on a test day by the same positive
factor leaves it unchanged. It cannot assess the daily total.

## Reproduce the minute test

Save the linked file as `data/AAPL.csv`. Line 47,436 is the last row
on July 13. The [results](../results/aapl-sessions.json) include
each date's score and a digest of the counts used.

```sh
head -n 47436 data/AAPL.csv > build/days.csv
python3 scripts/session_rates.py build/days.csv --train 20
```

## Order-level comparisons

The [BX study](bx.md) uses five dates of individual order messages.
The original [LOBSTER comparison](historical.md) covers one date.

The following command fits the first session once and scores subsequent
ones without refitting. Use original LOBSTER filenames for the same
symbol. Repeat `--later` for each later pair. The script checks dates,
duplicate files and displayed depth. It excludes the first and last
ten seconds, as in the single-day experiment.

```sh
python3 scripts/measure_flow.py "$first_messages" "$first_book" \
  --later "$next_messages" "$next_book"
```

The [quote generator](quote-flow.md) still uses a single LOBSTER day.
Testing generated paths on later sessions remains an open question.
