"""Compare aggregate FIFO estimates with named orders. Mark only observed executions."""

import argparse
import csv
import json
import subprocess
from bisect import bisect_right
from collections import Counter
from dataclasses import dataclass, field
from itertools import zip_longest
from pathlib import Path

from measure_flow import NS, digest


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
        else:
            # A cancellation behind the tracked order cannot remove more than
            # the back of the queue. Cap the pessimistic estimate accordingly.
            self.upper = min(self.upper, displayed - self.size)
        self.lower = max(0, self.lower - qty)
        if order not in self.behind:
            self.ahead -= qty
        if not 0 <= self.lower <= self.ahead <= self.upper <= displayed - self.size:
            raise ValueError("inconsistent shares ahead")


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
    active = {}
    times, mids, fills = [], [], []
    first = {"1-100": [], "101+": []}
    conflicts = []
    counts = Counter()
    old = None
    for i, (msg, row) in enumerate(zip_longest(messages, books)):
        if msg is None or row is None:
            raise ValueError("unpaired input")
        sec, _, ns = msg[0].partition(".")
        t = int(sec) * NS + int(ns.ljust(9, "0"))
        kind, oid, qty, px, side = map(int, msg[1:])
        times.append(t)
        mids.append(int(row[0]) + int(row[2]))
        if old is not None and kind != 5:
            offset = 2 if side == 1 else 0
            if kind == 4:
                fills.append((i, side, px, qty))
            join = active.get(side)
            if join is None:
                if kind == 1 and px == int(old[offset]):
                    active[side] = Join(oid, px, qty, int(old[offset + 1]))
                    counts["tracked"] += 1
            else:
                # Other-side messages cannot change this side in the verified feed.
                tail = int(row[offset + 36])
                outcome = None
                if px == join.price:
                    total = next((int(row[j + 1]) for j in range(offset, 40, 4)
                                  if int(row[j]) == px), 0)
                    outcome = join.update(kind, oid, qty, total)
                if not outcome and side * (tail - join.price) > 0:
                    outcome = "left_window"
                if outcome:
                    counts[outcome] += 1
                    if outcome == "conflict":
                        conflicts.append(dict(row=i + 1, tracked=join.order, executed=oid,
                                              ahead=join.ahead))
                    elif join.early:
                        counts["optimistic_early"] += 1
                    if outcome == "fill":
                        if qty <= join.upper:
                            counts["pessimistic_missed"] += 1
                        group = "1-100" if join.ahead_at_entry <= 100 else "101+"
                        first[group].append(fills[-1])
                    del active[side]
        old = row
    counts["open_at_end"] = len(active)
    if counts["tracked"] != sum(counts[k] for k in ("cancel", "fill", "left_window",
                                                   "conflict", "open_at_end")):
        raise ValueError("missing tracked outcomes")
    groups = {"all_visible": fills, **first}
    return {"orders": dict(counts), "fifo_conflicts": conflicts,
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
