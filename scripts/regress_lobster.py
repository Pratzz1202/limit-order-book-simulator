"""Check every supported visible book update against its original LOBSTER row."""

import argparse
import csv
from decimal import Decimal
from itertools import zip_longest
from pathlib import Path
import subprocess

from convert_lobster_to_engine import convert


def compare(args, converted, quotes):
    count = 0
    with open(converted) as feed, open(quotes, newline="") as results, open(
        args.orderbook, newline=""
    ) as reference:
        actual = csv.DictReader(results)
        rows = zip_longest(feed, csv.reader(reference))
        for line, (message, expected) in enumerate(rows, 1):
            if message is None or expected is None:
                raise ValueError(f"message and order book lengths differ at line {line}")
            if message.startswith("#"):
                continue
            quote = next(actual, None)
            if not quote or int(quote["seq"]) != line or quote["symbol"] != args.symbol:
                raise ValueError(f"missing or misaligned quote at line {line}")
            if len(expected) < 4 * args.depth:
                raise ValueError(f"insufficient reference depth at line {line}")
            for level in range(1, args.depth + 1):
                for offset, side in [(0, "ask"), (2, "bid")]:
                    field = side if level == 1 else f"{side}{level}"
                    price = quote[f"best_{side}" if level == 1 else field]
                    pos = (level - 1) * 4 + offset
                    size = int(expected[pos + 1])
                    if size != int(quote[f"{field}_qty"]) or bool(price) != (size > 0):
                        raise ValueError(f"line {line}: {field} size or presence differs")
                    if size:
                        target = Decimal(expected[pos]) / args.px_scale
                        diff = abs(Decimal(price) - target)
                        if not diff.is_finite() or diff > args.tolerance:
                            raise ValueError(f"line {line}: {field} price {price}, expected {target}")
            count += 1
        if not count or next(actual, None) is not None:
            raise ValueError("empty comparison or extra quotes")
    print(f"Matched {count} visible updates at depth {args.depth}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", required=True)
    parser.add_argument("--orderbook", required=True)
    parser.add_argument("--engine", default="./build/orderbook_simulator")
    parser.add_argument("--tick-scale", type=int, default=10000)
    parser.add_argument("--px-scale", type=int, default=10000)
    parser.add_argument("--symbol", default="LOBSTER")
    parser.add_argument("--workdir", type=Path, default=Path("data"))
    parser.add_argument("--depth", type=int, default=1)
    parser.add_argument("--tolerance", type=Decimal, help="absolute price tolerance, default one tick")
    args = parser.parse_args()
    if min(args.tick_scale, args.px_scale, args.depth) < 1:
        parser.error("scales and depth must be positive")
    if args.tolerance is None:
        args.tolerance = Decimal(1) / args.tick_scale
    if not args.tolerance.is_finite() or args.tolerance < 0:
        parser.error("tolerance must be finite and nonnegative")
    args.workdir.mkdir(parents=True, exist_ok=True)
    converted = args.workdir / "lobster_converted.txt"
    quotes = args.workdir / "lobster_quotes.csv"
    events = args.workdir / "lobster_events.csv"
    try:
        convert(args.messages, converted, args.symbol, args.px_scale, strict=True)
        subprocess.run([args.engine, converted, "--quotes-csv", quotes, "--events-csv", events,
                        "--tick-scale", str(args.tick_scale), "--quotes-all", "--quotes-depth",
                        str(args.depth), "--trades-csv", "-", "--latency-csv", "-"], check=True)
        with open(events, newline="") as stream:
            for event in csv.DictReader(stream):
                if event["status"] == "REJECT":
                    raise ValueError(f"line {event['seq']}: {event['reason']}")
        compare(args, converted, quotes)
    except (OSError, ValueError, ArithmeticError, KeyError) as error:
        parser.exit(1, f"Comparison failed: {error}\n")


if __name__ == "__main__":
    main()
