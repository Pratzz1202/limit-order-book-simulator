"""Convert an already-decoded ITCH CSV into the engine's human input format."""

import argparse
import csv
import os
from decimal import Decimal, DecimalException, Inexact, localcontext
from pathlib import Path
from tempfile import NamedTemporaryFile

from feed_time import NS, clock, parse_ns


def normalize_side(s):
    if s is None:
        return None
    s = str(s).strip().upper()
    if s in ("B", "BUY"):
        return "BUY"
    if s in ("S", "SELL"):
        return "SELL"
    return None


def integer(row, field, default=None):
    raw = (row.get(field) or "").strip()
    if not raw and default is not None:
        return default
    if not raw.isascii() or not raw.isdigit() or not 0 < int(raw) <= 2147483647:
        raise ValueError(f"invalid {field} {raw!r}")
    return int(raw)


def price_text(raw, args):
    try:
        price = Decimal(raw)
        if not price.is_finite() or price <= 0:
            raise ValueError(f"invalid price {raw!r}")
        with localcontext() as ctx:
            ctx.traps[Inexact] = True
            scaled = price / args.px_scale
            if scaled.adjusted() >= 18:
                raise ValueError("price too large")
            scaled = scaled.quantize(Decimal(1).scaleb(-args.decimals))
    except DecimalException as exc:
        raise ValueError(f"invalid or inexact price {raw!r}") from exc
    result = format(scaled, "f")
    if len(result.replace(".", "")) > 18:
        raise ValueError("engine price exceeds 18 digits")
    return result


def make_time_converter(unit):
    """Preserve fractional event times without converting through floating point."""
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
            h, m = map(int, parts[:2])
            sec = parse_ns(parts[2])
            if not (0 <= h < 24 and 0 <= m < 60 and sec < 60 * NS):
                raise ValueError(f"time out of range: {raw!r}")
            return clock((h * 3600 + m * 60) * NS + sec)
        return clock(parse_ns(raw, divisor))

    return convert


def convert(reader, out, args):
    to_time = make_time_converter(args.time_unit)
    orders = {}
    if not reader.fieldnames or not {args.time_col, args.type_col, args.id_col} <= set(reader.fieldnames):
        raise ValueError("missing timestamp, message type or order ID header")
    for row in reader:
        def token(field):
            return (row.get(field) or "").strip()

        kind = token(args.type_col).upper()
        if kind not in {"A", "F", "ADD", "D", "DELETE", "C", "X", "CANCEL", "E",
                        "EXECUTE", "U", "REPLACE"}:
            continue
        ts = to_time(token(args.time_col))
        oid = integer(row, args.id_col)
        if kind in ("A", "F", "ADD"):
            if oid in orders:
                raise ValueError(f"duplicate live order {oid}")
            side = normalize_side(token(args.side_col))
            if not side:
                raise ValueError("invalid side")
            qty = integer(row, args.qty_col)
            px = price_text(token(args.price_col), args)
            symbol = token(args.symbol_col) or args.symbol or "DEFAULT"
            owner = token(args.owner_col)
            if any(c.isspace() or c in ',"' for c in symbol + owner):
                raise ValueError("invalid symbol or owner")
            owner = f" owner={owner}" if owner else ""
        else:
            if oid not in orders:
                if kind in ("D", "DELETE"):
                    continue  # Deletion of an order outside the captured history.
                raise ValueError(f"unknown order {oid}")
            side, px, qty, symbol, owner = orders[oid]
            if kind in ("D", "DELETE") or (kind == "CANCEL" and not token(args.qty_col)):
                qty = 0
            elif kind in ("U", "REPLACE"):
                new_id = integer(row, args.new_id_col, oid)
                if new_id != oid and new_id in orders:
                    raise ValueError(f"duplicate live order {new_id}")
                qty = integer(row, args.new_qty_col, qty)
                if token(args.new_price_col):
                    px = price_text(token(args.new_price_col), args)
                if new_id != oid:
                    out.write(f"{ts} CANCEL id={oid} symbol={symbol}\n")
                    del orders[oid]
                    oid = new_id
            else:
                # Execution messages describe resting depth reductions only.
                qty -= integer(row, args.qty_col)
                if qty < 0:
                    raise ValueError(f"reduction exceeds remaining quantity of {oid}")

        if not qty:
            out.write(f"{ts} CANCEL id={oid} symbol={symbol}\n")
            del orders[oid]
            continue
        if oid in orders:
            out.write(f"{ts} MODIFY id={oid} price={px} qty={qty} symbol={symbol}\n")
        else:
            out.write(f"{ts} LIMIT {side} {px} {qty} id={oid} symbol={symbol}{owner}\n")
        orders[oid] = side, px, qty, symbol, owner


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--input", required=True, help="ITCH CSV file (already decoded)")
    p.add_argument("--out", required=True, help="Output engine text file")
    p.add_argument("--px-scale", default="10000", help="Price scale divisor")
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

    try:
        args.px_scale = Decimal(args.px_scale)
    except DecimalException:
        p.error("invalid --px-scale")
    if not args.px_scale.is_finite() or args.px_scale <= 0:
        p.error("--px-scale must be finite and positive")
    if not 0 <= args.decimals <= 17:
        p.error("--decimals must be between 0 and 17")
    target = Path(args.out)
    if target.resolve() == Path(args.input).resolve():
        p.error("input and output must differ")
    tmp = None
    try:
        target.parent.mkdir(parents=True, exist_ok=True)
        with open(args.input, newline="") as source, NamedTemporaryFile(
                "w", dir=target.parent, delete=False, newline="") as out:
            tmp = Path(out.name)
            reader = csv.DictReader(source, strict=True)
            try:
                convert(reader, out, args)
            except (ValueError, csv.Error) as exc:
                p.error(f"{args.input}:{reader.line_num}: {exc}")
        os.replace(tmp, target)
    except OSError as exc:
        p.error(str(exc))
    finally:
        if tmp is not None:
            tmp.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
