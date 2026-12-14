"""Analyze one regular-session LOBSTER pair after checking the displayed book."""

import argparse
import csv
import hashlib
import json
import math
import subprocess
from datetime import date
from itertools import zip_longest
from pathlib import Path
from statistics import mean

from feed_time import NS, parse_ns

BIN = 10 * NS
START, SPLIT, END = 34210 * NS, 46800 * NS, 57590 * NS
EVENT = {1: "add", 2: "cancel", 3: "cancel", 4: "execute"}


def band(qty):
    return 0 if qty <= 100 else 1 if qty <= 300 else 2


def imbalance(old, new):
    # A better price contributes its new queue. A worse one loses the old queue.
    old_ask, old_aq, old_bid, old_bq = old
    ask, aq, bid, bq = new
    buys = (bq if bid >= old_bid else 0) - (old_bq if bid <= old_bid else 0)
    sells = (aq if ask <= old_ask else 0) - (old_aq if ask >= old_ask else 0)
    return buys - sells


class Window:
    def __init__(self, start, end):
        self.start, self.end = start, end
        self.exposure = [0] * 3
        self.counts = {k: [0] * 3 for k in ("add", "cancel", "execute")}
        bins = (end - start) // BIN
        self.flow = [0] * bins
        self.fixed = [0] * bins
        self.move = [0] * bins

    def observe(self, previous, now, old, new, kind, price, direction):
        elapsed = min(now, self.end) - max(previous, self.start)
        if elapsed > 0:
            self.exposure[band(old[1])] += elapsed
            self.exposure[band(old[3])] += elapsed
        if not self.start <= now < self.end:
            return

        i = (now - self.start) // BIN
        delta = imbalance(old, new)
        self.flow[i] += delta
        if old[0] == new[0] and old[2] == new[2]:
            self.fixed[i] += delta
        self.move[i] += new[0] + new[2] - old[0] - old[2]

        side = 2 if direction == 1 else 0
        if kind in EVENT and price == old[side]:
            self.counts[EVENT[kind]][band(old[side + 1])] += 1

    def series(self, feature):
        # A lag never straddles the train/test boundary.
        y = [ticks / 200 for ticks in self.move]  # twice the midpoint, 100 ticks/cent
        if feature == "previous":
            return self.flow[:-1], y[1:]
        return (self.flow if feature == "same" else self.fixed), y


def collect(messages, books):
    train, test = Window(START, SPLIT), Window(SPLIT, END)
    previous = old = None
    for msg, book in zip_longest(messages, books):
        if msg is None or book is None:
            raise ValueError("unpaired rows")
        now = parse_ns(msg[0])
        new = tuple(map(int, book[:4]))
        if previous is None:
            if not START - BIN <= now < START:
                raise ValueError("missing opening observation")
        else:
            kind, price, direction = int(msg[1]), int(msg[4]), int(msg[5])
            for window in (train, test):
                window.observe(previous, now, old, new, kind, price, direction)
        previous, old = now, new
    if previous is None or not END <= previous <= END + BIN:
        raise ValueError("missing closing observation")
    for window in (train, test):
        if sum(window.exposure) != 2 * (window.end - window.start):
            raise ValueError("incomplete exposure")
    return train, test


def compare_rates(counts, exposure, observed, elapsed):
    """Frozen intensities per side-second and log score gain over one rate."""
    if min(exposure) <= 0 or min(counts) <= 0 or not sum(observed):
        raise ValueError("insufficient events or exposure to score without smoothing")
    flat = sum(counts) * NS / sum(exposure)
    rates = [n * NS / t for n, t in zip(counts, exposure)]
    gain = sum(n * math.log(rate / flat) - (rate - flat) * t / NS
               for rate, n, t in zip(rates, observed, elapsed))
    return flat, rates, gain


def rate_score(train, test, kind):
    counts, observed = train.counts[kind], test.counts[kind]
    flat, rates, gain = compare_rates(counts, train.exposure, observed, test.exposure)
    return dict(train_counts=counts, test_counts=observed, flat=round(flat, 6),
                per_second=[round(r, 6) for r in rates], nats_per_event=round(gain / sum(observed), 6))


def price_score(train, test, feature):
    x, y = train.series(feature)
    mx, my = mean(x), mean(y)
    variance = sum((v - mx)**2 for v in x)
    if not variance:
        raise ValueError("constant training flow")
    slope = sum((v - mx) * (w - my) for v, w in zip(x, y)) / variance
    intercept = my - mx * slope
    u, v = test.series(feature)
    baseline = sum(w**2 for w in v)
    if not baseline:
        raise ValueError("no midpoint movement in test period")
    loss = sum((w - intercept - slope * z)**2 for z, w in zip(u, v))
    drift_loss = sum((w - my)**2 for w in v)
    return dict(train_bins=len(x), test_bins=len(u), intercept_cents=round(intercept, 6),
                training_mean_cents=round(my, 6),
                reduction_vs_training_mean=round(1 - loss / drift_loss, 6) if drift_loss else None,
                cents_per_100_shares=round(100 * slope, 6),
                error_reduction=round(1 - loss / baseline, 6))


def digest(path):
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(block)
    return sha.hexdigest()


def checked_windows(messages, books, checker):
    checked = subprocess.check_output([checker, messages, books], text=True)
    with messages.open() as m, books.open() as b:
        train, test = collect(csv.reader(m), csv.reader(b))
    return checked, train, test


def analyze(messages, books, checker):
    checked, train, test = checked_windows(messages, books, checker)
    return {
        "sha256": [digest(messages), digest(books)],
        "replay": dict((k, int(v)) for k, v in (s.split("=") for s in checked.split())),
        "train_side_ns": train.exposure,
        "test_side_ns": test.exposure,
        "rates": {k: rate_score(train, test, k) for k in train.counts},
        "midpoint": {f: price_score(train, test, f) for f in ("same", "fixed", "previous")},
    }


def day_rates(pairs, checker):
    """Freeze full-day rates once. Every later file must be a distinct session."""
    symbol = previous = training = None
    seen = set()
    scores = {}
    for messages, books in pairs:
        ticker, day, suffix = messages.name.split("_", 2)
        session = date.fromisoformat(day)
        if (suffix != "34200000_57600000_message_10.csv" or not ticker or
                books.name != messages.name.replace("_message_", "_orderbook_")):
            raise ValueError("expected paired regular-session LOBSTER filenames")
        if previous and (symbol != ticker or session <= previous):
            raise ValueError("expected one symbol and strictly increasing dates")
        symbol, previous = ticker, session
        hashes = [digest(messages), digest(books)]
        if seen.intersection(hashes):
            raise ValueError("repeated file contents")
        seen.update(hashes)
        _, morning, afternoon = checked_windows(messages, books, checker)
        morning.exposure = [a + b for a, b in zip(morning.exposure, afternoon.exposure)]
        for k in morning.counts:
            morning.counts[k] = [a + b for a, b in zip(morning.counts[k], afternoon.counts[k])]
        scores[day] = {"sha256": hashes, "side_ns": morning.exposure}
        if training is None:
            training = morning
            scores[day]["training_counts"] = training.counts
        else:
            scores[day]["rates"] = {k: rate_score(training, morning, k) for k in training.counts}
    return {"symbol": symbol, "dates": scores}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("messages", type=Path)
    parser.add_argument("orderbook", type=Path)
    parser.add_argument("--checker", type=Path, default=Path("build/lobster_depth"))
    parser.add_argument("--later", type=Path, nargs=2, action="append", metavar=("MESSAGES", "BOOK"),
                        help="test frozen first-day rates on later same-symbol sessions")
    args = parser.parse_args()
    try:
        if args.later:
            report = day_rates([(args.messages, args.orderbook), *args.later], args.checker)
        else:
            report = analyze(args.messages, args.orderbook, args.checker)
    except subprocess.CalledProcessError:
        parser.exit(1, "Depth check failed. No scores computed.\n")
    except (ValueError, OSError, csv.Error) as error:
        parser.exit(1, f"{error}\n")
    print(json.dumps(report, indent=2))
