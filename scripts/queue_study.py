"""Compare aggregate FIFO estimates with named orders. Mark only observed executions."""

import argparse
import csv
import json
import subprocess
from bisect import bisect_right
from collections import Counter
from dataclasses import dataclass, field
from math import log1p
from itertools import zip_longest
from pathlib import Path

from feed_time import NS, parse_ns
from measure_flow import digest


# Models see only aggregate quantities. An order's own messages stop scoring.
WEIGHTS = {"linear": float, "sqrt": lambda q: q ** 0.5, "square": lambda q: q * q, "log": log1p}


def advance(front, other_before, removed, weight):
    """Expected shares ahead after another order cancels at this level."""
    back = max(0, other_before - front)
    if not front or not back:
        return max(0, front - removed)
    p_behind = weight(back) / (weight(front) + weight(back))
    return min(other_before - removed, max(0, front - removed * (1 - p_behind)))


@dataclass
class Join:
    order: int
    price: int
    size: int
    ahead_at_entry: int
    behind: set = field(default_factory=set)
    early: bool = False

    def __post_init__(self):
        self.lower = self.upper = self.ahead = self.ahead_at_entry
        self.estimates = dict.fromkeys(WEIGHTS, self.ahead_at_entry)

    def update(self, kind, order, qty, displayed):
        """Keep estimates blind to other orders' IDs. Use IDs only for the audit."""
        if order == self.order:
            if kind in (2, 3):
                return "cancel"
            if kind != 4 or qty > self.size:
                raise ValueError("inconsistent tracked order")
            return "conflict" if self.ahead else "fill"
        if kind == 1:
            self.behind.add(order)
            return
        if kind == 4:
            if order in self.behind:
                return "conflict"
            self.early |= qty > self.lower
            self.upper -= qty
            for name, front in self.estimates.items():
                self.estimates[name] = max(0, front - qty)
        else:
            # A cancellation behind the tracked order cannot remove more than
            # the back of the queue. Cap the pessimistic estimate accordingly.
            self.upper = min(self.upper, displayed - self.size)
            for name, front in self.estimates.items():
                self.estimates[name] = advance(front, displayed - self.size + qty, qty, WEIGHTS[name])
        self.lower = max(0, self.lower - qty)
        if order not in self.behind:
            self.ahead -= qty
        if not 0 <= self.lower <= self.ahead <= self.upper <= displayed - self.size:
            raise ValueError("inconsistent shares ahead")


class Tracker:
    """Track all existing-best joins. Price windows and venue clocks belong to the caller."""

    def __init__(self):
        self.active = {}
        self.counts = Counter()
        self.conflicts = []
        self.errors = Counter()
        self.observations = 0

    def event(self, row, side, price, kind, oid, qty, displayed, at_best=False):
        filled = None
        key = side, price
        live = self.active.get(key, {})
        for tracked, join in list(live.items()):
            outcome = join.update(kind, oid, qty, displayed)
            if not outcome:
                if kind in (2, 3):
                    self.observations += 1
                    for name, estimate in join.estimates.items():
                        self.errors[name] += abs(estimate - join.ahead)
                    self.errors["optimistic"] += join.ahead - join.lower
                    self.errors["pessimistic"] += join.upper - join.ahead
                continue
            del live[tracked]
            self.counts[outcome] += 1
            if outcome == "conflict":
                self.conflicts.append(dict(row=row, tracked=tracked, executed=oid, ahead=join.ahead))
            elif join.early:
                self.counts["optimistic_early"] += 1
            if outcome == "fill":
                if qty <= join.upper:
                    self.counts["pessimistic_missed"] += 1
                filled = join.ahead_at_entry
        if kind == 1 and at_best and displayed > qty:
            if oid in live:
                raise ValueError("duplicate tracked order")
            live[oid] = Join(oid, price, qty, displayed - qty)
            self.counts["tracked"] += 1
        if live:
            self.active[key] = live
        else:
            self.active.pop(key, None)
        return filled

    def trim(self, side, tail):
        for key in list(self.active):
            if side == key[0] and side * (tail - key[1]) > 0:
                self.counts["left_window"] += len(self.active.pop(key))

    def summary(self):
        counts = self.counts.copy()
        counts["open_at_end"] = sum(map(len, self.active.values()))
        if counts["tracked"] != sum(counts[k] for k in ("cancel", "fill", "left_window",
                                                       "conflict", "open_at_end")):
            raise ValueError("missing tracked outcomes")
        return dict(orders=dict(counts), conflict_makers=len({c["executed"] for c in self.conflicts}),
                    observations=self.observations,
                    mae_shares={k: round(v / self.observations, 6) for k, v in self.errors.items()})


def markouts(timestamps, mids, fills, horizon):
    # Prices are in 1/10000 dollars. mids stores twice the midpoint.
    shares = observed = edge = drift = 0
    for i, side, price, qty in fills:
        target = timestamps[i] + horizon * NS
        if target > timestamps[-1]:
            continue
        j = bisect_right(timestamps, target) - 1
        observed += 1
        shares += qty
        edge += qty * side * (mids[i - 1] - 2 * price)
        drift += qty * side * (mids[j] - mids[i - 1])
    if not shares:
        return dict(messages=0, shares=0)
    return dict(messages=observed, shares=shares, edge_cents=round(edge / (200 * shares), 5),
                drift_cents=round(drift / (200 * shares), 5),
                markout_cents=round((edge + drift) / (200 * shares), 5))


def study(messages, books):
    tracker = Tracker()
    times, mids, fills = [], [], []
    first = {"1-100": [], "101+": []}
    old = None
    for i, (msg, row) in enumerate(zip_longest(messages, books)):
        if msg is None or row is None:
            raise ValueError("unpaired input")
        t = parse_ns(msg[0])
        kind, oid, qty, px, side = map(int, msg[1:])
        times.append(t)
        mids.append(int(row[0]) + int(row[2]))
        if old is not None and kind != 5:
            offset = 2 if side == 1 else 0
            if kind == 4:
                fills.append((i, side, px, qty))
            total = next((int(row[j + 1]) for j in range(offset, 40, 4) if int(row[j]) == px), 0)
            filled = tracker.event(i + 1, side, px, kind, oid, qty, total, px == int(old[offset]))
            if filled is not None:
                first["1-100" if filled <= 100 else "101+"].append(fills[-1])
            tracker.trim(side, int(row[offset + 36]))
        old = row
    groups = {"all_visible": fills, **first}
    return {**tracker.summary(), "fifo_conflicts": tracker.conflicts,
            "markouts": {k: {str(h): markouts(times, mids, v, h) for h in (1, 10)}
                         for k, v in groups.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("messages", type=Path)
    parser.add_argument("orderbook", type=Path)
    parser.add_argument("--checker", type=Path, default=Path("build/lobster_depth"))
    args = parser.parse_args()
    try:
        subprocess.run([args.checker, args.messages, args.orderbook], check=True, stdout=subprocess.DEVNULL)
        with args.messages.open() as m, args.orderbook.open() as b:
            result = study(csv.reader(m), csv.reader(b))
        result["sha256"] = [digest(args.messages), digest(args.orderbook)]
        print(json.dumps(result, indent=2))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{exc}\n")
