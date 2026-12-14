"""Compare best-queue execution rates across Nasdaq BX TotalView-ITCH 5.0 days."""

import argparse
import gzip
import io
import json
import math
import struct
from collections import Counter
from datetime import datetime
from pathlib import Path

from measure_flow import END, NS, START, band, compare_rates, digest

LENGTH = {b"A": 36, b"F": 40, b"X": 23, b"D": 19, b"E": 31, b"C": 36, b"U": 35}
SYMBOLS = ("AAPL", "GOOG")


def frames(stream):
    while prefix := stream.read(2):
        size = int.from_bytes(prefix, "big")
        msg = stream.read(size)
        if len(prefix) != 2 or size < 11 or len(msg) != size:
            raise ValueError("invalid ITCH frame")
        yield msg


class Book:
    def __init__(self, tracker=None):
        self.tracker = tracker
        self.orders = {}
        self.levels = {b"B": Counter(), b"S": Counter()}
        self.last = 0
        self.exposure = [0, 0, 0]
        self.executions = [0, 0, 0]
        self.empty_ns = 0
        self.away = 0

    def advance(self, now):
        if now < self.last:
            raise ValueError("out-of-order timestamp")
        elapsed = min(now, END) - max(self.last, START)
        if elapsed > 0:
            for side, levels in self.levels.items():
                if levels:
                    best = max(levels) if side == b"B" else min(levels)
                    self.exposure[band(levels[best])] += elapsed
                else:
                    self.empty_ns += elapsed
        self.last = now

    def add(self, oid, side, qty, px):
        if not oid or oid in self.orders or side not in self.levels or not qty or not px:
            raise ValueError("invalid add")
        levels = self.levels[side]
        observe = self.tracker is not None and START <= self.last < END
        at_best = observe and levels[px] > 0 and px == (max(levels) if side == b"B" else min(levels))
        self.orders[oid] = side, qty, px
        levels[px] += qty
        if observe:
            self.tracker.event(self.last, side, px, 1, oid, qty, levels[px], at_best)

    def apply(self, msg, symbol):
        kind = msg[:1]
        if len(msg) != LENGTH[kind]:
            raise ValueError("invalid order message length")
        self.advance(int.from_bytes(msg[5:11], "big"))
        oid, = struct.unpack_from(">Q", msg, 11)
        if kind in (b"A", b"F"):
            side, qty, stock, px = struct.unpack_from(">cI8sI", msg, 19)
            if stock.rstrip() != symbol:
                raise ValueError("stock locate mismatch")
            self.add(oid, side, qty, px)
            return
        if oid not in self.orders:
            raise ValueError(f"unknown order {oid}")
        side, qty, px = self.orders[oid]
        levels = self.levels[side]
        if kind in (b"E", b"C") and START <= self.last < END:
            best = max(levels) if side == b"B" else min(levels)
            if px == best:
                self.executions[band(levels[px])] += 1
            else:
                self.away += 1
        removed = qty if kind in (b"D", b"U") else int.from_bytes(msg[19:23], "big")
        if not 0 < removed <= qty:
            raise ValueError("invalid reduction")
        levels[px] -= removed
        if self.tracker is not None and START <= self.last < END:
            event = 4 if kind in (b"E", b"C") else 3 if removed == qty else 2
            self.tracker.event(self.last, side, px, event, oid, removed, levels[px])
        if not levels[px]:
            del levels[px]
        if qty == removed:
            del self.orders[oid]
        else:
            self.orders[oid] = side, qty - removed, px
        if kind == b"U":
            new_id, size, price = struct.unpack_from(">QII", msg, 19)
            if new_id == oid:
                raise ValueError("replacement reused old reference")
            self.add(new_id, side, size, price)


def read_day(stream, trackers=None):
    books = {s.encode(): Book(trackers[s] if trackers else None) for s in SYMBOLS}
    locates = {}
    events = []
    times = []
    for msg in frames(stream):
        kind, locate = msg[:1], msg[1:3]
        if events and events[-1] == b"C":
            raise ValueError("data after end of messages")
        if kind == b"S":
            events.append(msg[11:])
            times.append(int.from_bytes(msg[5:11], "big"))
        elif kind == b"R":
            if len(msg) != 39:
                raise ValueError("invalid stock directory length")
            symbol = msg[11:19].rstrip()
            if locate in locates:
                raise ValueError("duplicate stock locate")
            if symbol in books:
                if symbol in locates.values():
                    raise ValueError("duplicate directory entry")
                locates[locate] = symbol
        elif locate in locates and kind in LENGTH:
            symbol = locates[locate]
            books[symbol].apply(msg, symbol)
    if events != [b"O", b"S", b"Q", b"M", b"E", b"C"]:
        raise ValueError(f"incomplete session {events}")
    if times != sorted(times) or times[2] > START or times[3] < END:
        raise ValueError("session does not span study window")
    if set(locates.values()) != books.keys():
        raise ValueError("missing stock directory")
    for book in books.values():
        book.advance(max(END, book.last))
    return {s.decode(): b for s, b in books.items()}


def score(train, test, merge_large=False):
    def group(values):
        return [values[0], sum(values[1:])] if merge_large else values

    counts, exposure = group(train.executions), group(train.exposure)
    observed, elapsed = group(test.executions), group(test.exposure)
    if not min(counts) or not min(exposure) or not sum(observed) or not sum(elapsed):
        return None
    flat, rates, gain = compare_rates(counts, exposure, observed, elapsed)
    expected = sum(r * t for r, t in zip(rates, elapsed)) / NS
    baseline = flat * sum(elapsed) / NS
    n = sum(observed)
    # Split the log score into total count and allocation across queue sizes.
    total_gain = n * math.log(expected / baseline) - expected + baseline
    return dict(nats_per_event=round(gain / n, 6),
                count_gain=round(total_gain / n, 6),
                allocation_gain=round((gain - total_gain) / n, 6),
                expected=round(expected, 2), flat_expected=round(baseline, 2))


def compare(paths):
    results, seen = {}, set()
    training = None
    for path in paths:
        day = datetime.strptime(path.name, "%Y%m%d.BX_ITCH_50.gz").date().isoformat()
        sha = digest(path)
        if sha in seen or (results and day <= max(results)):
            raise ValueError("expected distinct files in chronological order")
        seen.add(sha)
        with gzip.open(path) as raw, io.BufferedReader(raw, 1024 * 1024) as stream:
            books = read_day(stream)
        row = results[day] = {"sha256": sha}
        for symbol, book in books.items():
            if not sum(book.exposure):
                raise ValueError(f"no displayed quotes for {symbol}")
            if sum(book.exposure) + book.empty_ns != 2 * (END - START):
                raise ValueError("incomplete exposure")
            item = row[symbol] = dict(side_ns=book.exposure, empty_side_ns=book.empty_ns,
                                      executions=book.executions, away=book.away)
            if training:
                item["three_bands"] = score(training[symbol], book)
                item["two_bands"] = score(training[symbol], book, merge_large=True)
        if training is None:
            training = books
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("train", type=Path)
    parser.add_argument("later", type=Path, nargs="+")
    args = parser.parse_args()
    try:
        print(json.dumps(compare([args.train, *args.later]), indent=2))
    except (ValueError, OSError, EOFError) as exc:
        parser.exit(1, f"{exc}\n")
