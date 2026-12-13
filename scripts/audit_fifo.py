"""Audit every visible execution against a reconstructed per-price FIFO queue."""

import argparse
import csv
import json
import subprocess
from collections import Counter
from dataclasses import dataclass, field
from itertools import zip_longest
from pathlib import Path

from feed_time import parse_ns
from measure_flow import digest


@dataclass
class Lot:
    row: int
    time: int
    shares: int


@dataclass
class Level:
    # Quantity already present when this price entered the observable window.
    unknown: int = 0
    known: dict = field(default_factory=dict)


def audit(messages, books):
    levels = {}
    live = {}
    counts = Counter()
    conflicts = []
    pending = []
    last = None

    def finish_batch():
        for item, older in pending:
            left = sum(lot.shares for _, lot in older)
            if any(lot.shares and oid not in live for oid, lot in older):
                left = None  # The price fell out of view before this timestamp ended.
            item["older_left_at_timestamp_end"] = left
        pending.clear()

    for row, (msg, book) in enumerate(zip_longest(messages, books), 1):
        if msg is None or book is None:
            raise ValueError(f"unpaired row {row}")
        now = parse_ns(msg[0])
        if now != last:
            finish_batch()
        last = now
        kind, oid, qty, price, side = map(int, msg[1:])
        key = side, price
        if row > 1 and kind != 5:
            level = levels.setdefault(key, Level())
            if kind == 1:
                if oid in live:
                    raise ValueError(f"row {row}: duplicate live order")
                level.known[oid] = Lot(row, now, qty)
                live[oid] = key
            elif oid not in live:
                level.unknown -= qty
                if level.unknown < 0:
                    raise ValueError(f"row {row}: unknown order exceeds initial quantity")
                if kind == 4:
                    counts["unseen_add"] += 1
            else:
                if live[oid] != key:
                    raise ValueError(f"row {row}: wrong side or price")
                maker = level.known[oid]
                if qty > maker.shares or (kind == 3 and qty != maker.shares) or (
                        kind == 2 and qty == maker.shares):
                    raise ValueError(f"row {row}: invalid order reduction")
                if kind == 4:
                    first = next(iter(level.known))
                    if first != oid:
                        older = []
                        for order, lot in level.known.items():
                            if order == oid:
                                break
                            older.append((order, lot))
                        item = dict(row=row, maker=oid, added=maker.row, first=first,
                                    first_added=older[0][1].row, older_shares=sum(x.shares for _, x in older),
                                    arrival_gap_ns=maker.time - older[0][1].time)
                        conflicts.append(item)
                        pending.append((item, older))
                        counts["older_known"] += 1
                    elif level.unknown:
                        counts["unknown_ahead"] += 1
                    else:
                        counts["oldest_known"] += 1
                maker.shares -= qty
                if not maker.shares:
                    del level.known[oid]
                    del live[oid]

        # A price that leaves the window loses its order history. A returning
        # price starts with unknown quantity, even if its size looks unchanged.
        if kind == 5 and row > 1:
            continue
        sides = (-1, 1) if row == 1 else (side,)
        for direction in sides:
            offset = 2 if direction == 1 else 0
            visible = {int(book[i]): int(book[i + 1]) for i in range(offset, len(book), 4)}
            for k in list(levels):
                if k[0] == direction and k[1] not in visible:
                    for order in levels.pop(k).known:
                        del live[order]
            for px, size in visible.items():
                if (direction, px) not in levels:
                    levels[direction, px] = Level(size)
        if row > 1 and kind != 5:
            total = level.unknown + sum(x.shares for x in level.known.values())
            if total != visible.get(price, 0):
                raise ValueError(f"row {row}: per-order sizes disagree with displayed depth")
    finish_batch()
    return dict(executions=sum(counts.values()), outcomes=dict(counts), conflicts=conflicts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("messages", type=Path)
    parser.add_argument("orderbook", type=Path)
    parser.add_argument("--checker", type=Path, default=Path("build/lobster_depth"))
    args = parser.parse_args()
    try:
        subprocess.run([args.checker, args.messages, args.orderbook], check=True, stdout=subprocess.DEVNULL)
        with args.messages.open() as m, args.orderbook.open() as b:
            result = audit(csv.reader(m), csv.reader(b))
        result["sha256"] = [digest(args.messages), digest(args.orderbook)]
        print(json.dumps(result, indent=2))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{exc}\n")
