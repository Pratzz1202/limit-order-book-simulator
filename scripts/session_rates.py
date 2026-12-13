"""Score a fixed time-of-day profile against a constant rate on later, complete dates."""

import argparse
import csv
import hashlib
import json
import math
from datetime import datetime
from pathlib import Path
from statistics import mean
from zoneinfo import ZoneInfo


def sessions(rows):
    eastern = ZoneInfo("America/New_York")
    by_day = {}
    for row in rows:
        ts = datetime.fromisoformat(row["timestamp"])
        if ts.tzinfo is None:
            raise ValueError("timestamps must include a UTC offset")
        ts = ts.astimezone(eastern)
        minute = ts.hour * 60 + ts.minute - 570
        if not 0 <= minute < 390:
            continue
        count = float(row["trade_count"])
        day = by_day.setdefault(ts.date().isoformat(), {})
        if (minute in day or ts.second or ts.microsecond or ts.weekday() >= 5 or
                not count.is_integer() or count < 0):
            raise ValueError(f"invalid or duplicate minute at {ts}")
        day[minute] = int(count)
    complete = {d: [day[i] for i in range(390)] for d, day in sorted(by_day.items())
                if len(day) == 390}
    return complete, sorted(by_day.keys() - complete.keys())


def evaluate(days, training):
    ordered = sorted(days)
    if not 1 <= training <= len(days) - 2:
        raise ValueError("need training data and at least two complete test dates")
    rates = [mean(column) for column in zip(*(days[d] for d in ordered[:training]))]
    if min(rates) <= 0:
        raise ValueError("zero training rate")
    flat = mean(rates)
    scores = []
    for date in ordered[training:]:
        counts = days[date]
        if sum(counts) == 0:
            raise ValueError("no observed trades")
        gain = sum(n * math.log(r / flat) - (r - flat) for n, r in zip(counts, rates))
        scores.append((date, gain / sum(counts)))
    return dict(training=ordered[:training], constant_per_minute=round(flat, 3),
                test_dates=len(scores), improved=sum(g > 0 for _, g in scores),
                mean_daily_gain=round(mean(g for _, g in scores), 6),
                nats_per_trade={d: round(g, 6) for d, g in scores})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("--train", type=int, default=20)
    args = parser.parse_args()
    with args.csv.open(newline="") as source:
        days, skipped = sessions(csv.DictReader(source))
    report = {"full_session": evaluate(days, args.train),
              "excluding_first_last_30": evaluate({d: v[30:-30] for d, v in days.items()}, args.train)}
    normalized = "".join(f"{d},{i},{n}\n" for d, counts in days.items() for i, n in enumerate(counts))
    report["counts_sha256"] = hashlib.sha256(normalized.encode()).hexdigest()
    report["incomplete_dates"] = skipped
    print(json.dumps(report, indent=2))
