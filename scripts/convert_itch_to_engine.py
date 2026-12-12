"""Convert an already-decoded ITCH CSV into the engine's human input format."""

import argparse
import csv
import os
import sys

def normalize_side(s):
    if s is None:
        return None
    s = str(s).strip().upper()
    if s in ("B", "BUY"):
        return "BUY"
    if s in ("S", "SELL"):
        return "SELL"
    return None

def parse_float(val):
    if val is None or val == "":
        return None
    try:
        return float(val)
    except ValueError:
        return None

def parse_int(val):
    if val is None or val == "":
        return None
    try:
        return int(val)
    except ValueError:
        return None

def make_time_converter(unit):
    """Convert time since midnight to the engine's one-second resolution."""
    divisor = {"hms": None, "seconds": 1, "millis": 10**3,
               "micros": 10**6, "nanos": 10**9}[unit]

    def convert(raw):
        raw = (raw or "").strip()
        if not raw:
            raise ValueError("empty timestamp")
        if divisor is None:
            parts = raw.split(":")
            if len(parts) != 3:
                raise ValueError(f"expected HH:MM:SS, got {raw!r}")
            h, m, sec = (int(p) for p in parts)
            if not (0 <= h < 24 and 0 <= m < 60 and 0 <= sec < 60):
                raise ValueError(f"time out of range: {raw!r}")
            return f"{h:02d}:{m:02d}:{sec:02d}"
        total = int(float(raw) // divisor)
        if not 0 <= total < 24 * 3600:
            raise ValueError(
                f"{raw!r} is {total}s after midnight, outside a single day "
                f"-- is --time-unit {unit} correct?"
            )
        return f"{total // 3600:02d}:{(total % 3600) // 60:02d}:{total % 60:02d}"

    return convert

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--input", required=True, help="ITCH CSV file (already decoded)")
    p.add_argument("--out", required=True, help="Output engine text file")
    p.add_argument("--px-scale", type=float, default=10000.0, help="Price scale divisor")
    p.add_argument("--symbol", default="")

    p.add_argument("--time-col", default="timestamp")
    p.add_argument("--type-col", default="type")
    p.add_argument("--id-col", default="order_id")
    p.add_argument("--side-col", default="side")
    p.add_argument("--price-col", default="price")
    p.add_argument("--qty-col", default="qty")
    p.add_argument("--symbol-col", default="symbol")
    p.add_argument("--new-id-col", default="new_order_id")
    p.add_argument("--new-price-col", default="new_price")
    p.add_argument("--new-qty-col", default="new_qty")
    p.add_argument("--owner-col", default="owner")
    p.add_argument("--time-unit", default="nanos",
                   choices=["hms", "seconds", "millis", "micros", "nanos"],
                   help="unit of the timestamp column (default: nanos, as in raw ITCH)")
    p.add_argument("--decimals", type=int, default=6,
                   help="decimal places for converted prices")
    args = p.parse_args()

    to_time = make_time_converter(args.time_unit)
    outdir = os.path.dirname(args.out)
    if outdir:
        os.makedirs(outdir, exist_ok=True)

    orders = {}  # order_id -> (side, price, qty, owner, symbol)

    with open(args.input, newline="") as f, open(args.out, "w") as out:
        reader = csv.DictReader(f)
        if reader.fieldnames is None:
            print("[itch] missing header row in input CSV", file=sys.stderr)
            sys.exit(1)

        for lineno, row in enumerate(reader, start=2):
            try:
                ts = to_time(row.get(args.time_col, ""))
            except (ValueError, KeyError) as exc:
                print(f"[itch] {args.input}:{lineno}: bad timestamp: {exc}", file=sys.stderr)
                sys.exit(1)
            typ = str(row.get(args.type_col, "")).strip().upper()
            oid = parse_int(row.get(args.id_col))
            side = normalize_side(row.get(args.side_col))
            price = parse_float(row.get(args.price_col))
            qty = parse_int(row.get(args.qty_col))
            symbol = row.get(args.symbol_col, "") if args.symbol_col in row else ""
            if not symbol:
                symbol = args.symbol or "DEFAULT"

            new_oid = parse_int(row.get(args.new_id_col)) if args.new_id_col in row else None
            new_price = parse_float(row.get(args.new_price_col)) if args.new_price_col in row else None
            new_qty = parse_int(row.get(args.new_qty_col)) if args.new_qty_col in row else None
            owner = row.get(args.owner_col, "") if args.owner_col in row else ""

            if typ in ("A", "ADD"):
                if oid is None or side is None or price is None or qty is None:
                    continue
                px = price / args.px_scale
                owner_tok = f" owner={owner}" if owner else ""
                out.write(f"{ts} LIMIT {side} {px:.{args.decimals}f} {qty} id={oid} symbol={symbol}{owner_tok}\n")
                orders[oid] = (side, price, qty, owner, symbol)

            elif typ in ("D", "DELETE"):
                if oid is None:
                    continue
                if oid in orders:
                    symbol = orders[oid][4]
                out.write(f"{ts} CANCEL id={oid} symbol={symbol}\n")
                orders.pop(oid, None)

            elif typ in ("C", "CANCEL", "E", "EXECUTE"):
                if oid is None:
                    continue
                if oid not in orders:
                    continue
                side0, price0, qty0, owner0, sym0 = orders[oid]
                if qty is None:
                    # full cancel
                    out.write(f"{ts} CANCEL id={oid} symbol={sym0}\n")
                    orders.pop(oid, None)
                    continue
                newq = qty0 - qty
                if newq <= 0:
                    out.write(f"{ts} CANCEL id={oid} symbol={sym0}\n")
                    orders.pop(oid, None)
                else:
                    px = price0 / args.px_scale
                    out.write(f"{ts} MODIFY id={oid} price={px:.{args.decimals}f} qty={newq} symbol={sym0}\n")
                    orders[oid] = (side0, price0, newq, owner0, sym0)

            elif typ in ("U", "REPLACE"):
                if oid is None:
                    continue
                if oid not in orders:
                    continue
                side0, price0, qty0, owner0, sym0 = orders[oid]
                if new_price is None:
                    new_price = price0
                if new_qty is None:
                    new_qty = qty0
                if new_oid is None or new_oid == oid:
                    px = new_price / args.px_scale
                    out.write(f"{ts} MODIFY id={oid} price={px:.{args.decimals}f} qty={new_qty} symbol={sym0}\n")
                    orders[oid] = (side0, new_price, new_qty, owner0, sym0)
                else:
                    out.write(f"{ts} CANCEL id={oid} symbol={sym0}\n")
                    orders.pop(oid, None)
                    px = new_price / args.px_scale
                    owner_tok = f" owner={owner0}" if owner0 else ""
                    out.write(f"{ts} LIMIT {side0} {px:.{args.decimals}f} {new_qty} id={new_oid} symbol={sym0}{owner_tok}\n")
                    orders[new_oid] = (side0, new_price, new_qty, owner0, sym0)

            else:
                # Ignore unknown message types
                continue

if __name__ == "__main__":
    main()
