# Do trading rates carry over to later dates?

**Time of day helped estimate the number of reported trades.** On 39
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
observations can be correlated. The score compares rates without
assuming the counts follow a Poisson distribution exactly.

## Reproduce the minute test

Save the linked file as `data/AAPL.csv`. Line 47,436 is the last row
on July 13. The [results](../results/aapl-sessions.json) include
each date's score and a digest of the counts used.

```sh
head -n 47436 data/AAPL.csv > build/days.csv
python3 scripts/session_rates.py build/days.csv --train 20
```

## What remains untested?

The [queue-size experiment](historical.md#does-the-queue-size-improve-event-rates)
has two symbols on **one** date. It cannot establish whether the
visible execution rates by queue size hold up on later dates.

The following command fits the first session once and scores subsequent
ones without refitting. Use original LOBSTER filenames for the same
symbol. Repeat `--later` for each later pair. The script checks dates,
duplicate files and displayed depth. It excludes the first and last
ten seconds, as in the single-day experiment.

```sh
python3 scripts/measure_flow.py "$first_messages" "$first_book" \
  --later "$next_messages" "$next_book"
```

The [quote generator](quote-flow.md) tests spread, size and waiting-time
distributions on one date. For a multi-day study, compare a time-of-day baseline to a model
that also conditions on queue size, using independent order-level
sessions. Check realized spreads, queue sizes and interarrival times
as well as counts.
