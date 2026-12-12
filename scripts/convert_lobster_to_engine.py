"""Convert LOBSTER messages to visible book changes, preserving source line numbers."""

import argparse
import csv
from decimal import Decimal
from pathlib import Path


def timestamp(value):
    seconds = Decimal(value)
    if not 0 <= seconds < 86400:
        raise ValueError(f"invalid time {value}")
    s = int(seconds)
    return f"{s // 3600:02d}:{s // 60 % 60:02d}:{s % 60:02d}"


def convert(messages, output, symbol, scale, strict=False):
    orders = {}
    with open(messages, newline="") as source, open(output, "w") as dest:
        for line, row in enumerate(csv.reader(source), 1):
            if len(row) < 6:
                raise ValueError(f"line {line}: expected six message columns")
            time, kind, order_id, size, raw_price, direction = row[:6]
            kind = int(kind)
            if kind in (5, 6, 7):
                # Hidden executions, crosses and trading halts have no visible order change here.
                print(f"# skipped message type {kind}", file=dest)
                continue
            if kind not in (1, 2, 3, 4):
                raise ValueError(f"line {line}: unsupported message type {kind}")
            oid, qty = int(order_id), int(size)
            if not 0 < oid <= 2147483647 or not 0 < qty <= 2147483647:
                raise ValueError(f"line {line}: order ID or size outside the engine range")
            ts = timestamp(time)
            if kind == 1:
                if oid in orders or direction not in ("B", "1", "S", "-1"):
                    raise ValueError(f"line {line}: duplicate order or invalid side")
                side = "BUY" if direction in ("B", "1") else "SELL"
                price = Decimal(raw_price) / scale
                if not price.is_finite() or price <= 0:
                    raise ValueError(f"line {line}: invalid price")
                orders[oid] = price, qty
                event = f"LIMIT {side} {price:f} {qty} id={oid}"
            elif oid not in orders:
                if strict:
                    raise ValueError(f"line {line}: missing initial state for order {oid}")
                print(f"# unknown order {oid}", file=dest)
                continue
            else:
                # Partial cancels and visible executions both reduce displayed size.
                price, previous = orders[oid]
                remaining = 0 if kind == 3 else previous - qty
                if remaining < 0:
                    raise ValueError(f"line {line}: reduction exceeds resting size")
                if remaining == 0:
                    del orders[oid]
                    event = f"CANCEL id={oid}"
                else:
                    orders[oid] = price, remaining
                    event = f"MODIFY id={oid} price={price:f} qty={remaining}"
            print(f"{ts} {event} symbol={symbol}", file=dest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", required=True)
    parser.add_argument("--out", type=Path, default=Path("data/lobster_converted.txt"))
    parser.add_argument("--px-scale", type=int, default=10000)
    parser.add_argument("--symbol", default="LOBSTER")
    args = parser.parse_args()
    if args.px_scale <= 0:
        parser.error("--px-scale must be positive")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    convert(args.messages, args.out, args.symbol, args.px_scale)
