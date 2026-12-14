"""Single-symbol FIFO model independent of the three C++ price-level backends."""

from collections import Counter
import csv
from decimal import Decimal
from itertools import zip_longest
from pathlib import Path
from random import Random
import subprocess
import sys
from tempfile import TemporaryDirectory


def money(ticks):
    return f"{ticks // 100}.{ticks % 100:02d}"


def match(book, seq, oid, side, price, qty, tif, fills):
    # Dict order gives arrival order. The stable price sort preserves ties.
    eligible = sorted(
        ((k, p, q) for k, (s, p, q) in book.items()
         if s == -side and (price is None or side * (price - p) >= 0)),
        key=lambda row: side * row[1],
    )
    if tif == "FOK" and sum(q for _, _, q in eligible) < qty:
        return
    for maker, p, q in eligible:
        take = min(qty, q)
        buyer, seller = (oid, maker) if side == 1 else (maker, oid)
        fills.append((seq, p, take, buyer, seller))
        qty -= take
        if q == take:
            del book[maker]
        else:
            book[maker] = (-side, p, q - take)
        if not qty:
            break
    if qty and tif == "GTC":
        book[oid] = (side, price, qty)


def snapshot(book, seq):
    levels = [seq]
    for side in (1, -1):
        totals = Counter()
        for s, p, q in book.values():
            if s == side:
                totals[p] += q
        prices = sorted(totals, reverse=side == 1)
        for price in (prices + [0] * 3)[:3]:
            levels.extend((price, totals[price]))
    return tuple(levels)


def generate(seed, size):
    rng = Random(seed)
    book = {}
    fills, quotes, commands = [], [], []
    for seq in range(1, size + 1):
        event = rng.random()
        oid = seq
        side = rng.choice([1, -1])
        price = 10000 + rng.randrange(-9, 10)
        qty = rng.randint(1, 18)
        if book and event < 0.33:
            oid = rng.choice(list(book))
            side, old, remaining = book[oid]
            if event < 0.13:
                command = f"CANCEL id={oid}"
                del book[oid]
            else:
                if rng.randrange(2):
                    price = old
                command = f"MODIFY id={oid} price={money(price)} qty={qty}"
                if price == old and qty <= remaining:
                    book[oid] = (side, price, qty)
                else:
                    del book[oid]
                    match(book, seq, oid, side, price, qty, "GTC", fills)
        else:
            direction = "BUY" if side > 0 else "SELL"
            if event > 0.92:
                price, tif = None, "IOC"
                command = f"MARKET {direction} {qty} id={oid}"
            else:
                tif = rng.choice(["GTC"] * 7 + ["IOC", "FOK"])
                command = f"LIMIT {direction} {money(price)} {qty} id={oid} tif={tif}"
            match(book, seq, oid, side, price, qty, tif, fills)
        commands.append("09:30:00 " + command)
        quotes.append(snapshot(book, seq))
    return commands, fills, quotes


def ticks(value):
    n = Decimal(value or "0") * 100
    if n != int(n):
        raise ValueError("off-grid price")
    return int(n)


def depth(row):
    out = [int(row["seq"])]
    for side in ("bid", "ask"):
        for i in range(1, 4):
            key = side if i == 1 else f"{side}{i}"
            price = row["best_" + side if i == 1 else key]
            out.extend((ticks(price), int(row[key + "_qty"])))
    return tuple(out)


def trade(row):
    return (int(row["seq"]), ticks(row["price"]), int(row["qty"]),
            int(row["buy_id"]), int(row["sell_id"]))


def run(engine, seed, work):
    commands, fills, quotes = generate(seed, 10000)
    path = work / "orders.txt"
    path.write_text("\n".join(commands) + "\n")
    for backend in ("map", "flat", "ladder"):
        cwd = work / backend
        (cwd / "data").mkdir(parents=True)
        cmd = [engine, path, "--backend", backend, "--quotes-all", "--quotes-depth", "3",
               "--check-invariants-every", "1"]
        if backend == "ladder":
            cmd.append("--ladder-auto")
        subprocess.run(cmd, cwd=cwd, stdout=subprocess.DEVNULL, check=True, timeout=60)
        for name, expected, convert in (("trades", fills, trade), ("quotes", quotes, depth)):
            with (cwd / "data" / (name + ".csv")).open(newline="") as file:
                rows = map(convert, csv.DictReader(file))
                for n, (want, got) in enumerate(zip_longest(expected, rows), 1):
                    if want != got:
                        raise AssertionError(f"seed {seed} {backend} {name} row {n}: {want} vs {got}")
        with (cwd / "data/events.csv").open(newline="") as file:
            for row in csv.DictReader(file):
                if row["status"] == "REJECT":
                    raise AssertionError(f"unexpected rejection on seed {seed}, {backend}: {row}")
    print(f"seed={seed} events={len(commands)} trades={len(fills)} quotes={len(quotes)}")


def run_extended_features(engine, work):
    feed = work / "extended.txt"
    feed.write_text("\n".join([
        "09:30:00 LIMIT SELL 100.00 10 id=1 peak=4 owner=S1",
        "09:30:00 LIMIT BUY 100.00 1 id=10 owner=S1",
        "09:30:01 LIMIT BUY 98.00 5 id=2 tif=DAY owner=B1",
        "09:30:02 LIMIT BUY 0 4 id=3 peg=PRIMARY",
        "09:30:03 LIMIT BUY 0 4 id=4 peg=MID",
        "A,09:30:04,5,BUY,100.00,7,GTC,DEFAULT,B2",
        "09:30:05 LIMIT BUY 99.00 3 id=6 tif=GTD gtd=09:31:00",
        "O,09:31:00,DEFAULT",
        "A,09:31:01,7,BUY,101.00,6,GTC,DEFAULT,B3",
        "A,09:31:02,8,SELL,99.00,4,GTC,DEFAULT,S2",
        "C,09:31:03,DEFAULT",
        "16:00:00 MARKET SELL 2 id=9",
    ]) + "\n")
    baseline = {}
    for backend in ("map", "flat", "ladder"):
        cwd = work / ("ext_" + backend)
        (cwd / "data").mkdir(parents=True)
        cmd = [engine, feed, "--backend", backend, "--quotes-all", "--quotes-depth", "3",
               "--self-trade-prevention", "--check-invariants-every", "1"]
        if backend == "ladder":
            cmd.append("--ladder-auto")
        subprocess.run(cmd, cwd=cwd, stdout=subprocess.DEVNULL, check=True, timeout=30)
        def rows(name):
            with (cwd / "data" / name).open(newline="") as stream:
                return list(csv.DictReader(stream))

        rejects = [(r["order_id"], r["reason"]) for r in rows("events.csv") if r["status"] == "REJECT"]
        expiries = [r["order_id"] for r in rows("events.csv") if r["event"] == "EXPIRE"]
        if rejects != [("10", "SELF_TRADE")] or expiries != ["6", "2"]:
            raise AssertionError((backend, rejects, expiries))
        quotes = rows("quotes.csv")
        if [(q["seq"], q["best_ask"], q["ask_qty"]) for q in quotes[:2]] != [
                ("1", "100.00", "4"), ("3", "100.00", "4")]:
            raise AssertionError("self-trade rejection changed the resting ask")
        trades = [(r["price"], int(r["qty"]), int(r["buy_id"]), int(r["sell_id"]))
                  for r in rows("trades.csv")]
        if trades != [("100.00", 4, 5, 1), ("100.00", 3, 5, 1), ("101.00", 4, 7, 8),
                      ("101.00", 1, 7, 1), ("101.00", 1, 7, 1), ("99.00", 2, 4, 9)]:
            raise AssertionError((backend, trades))
        for name in ("trades.csv", "quotes.csv", "events.csv"):
            content = (cwd / "data" / name).read_bytes()
            if name not in baseline:
                baseline[name] = content
            elif baseline[name] != content:
                raise AssertionError(f"extended features: {backend} {name} differs from map")


if __name__ == "__main__":
    engine_path = Path(sys.argv[1]).resolve()
    for seed in (7, 42, 1202, 9913, 86753):
        with TemporaryDirectory() as tmp:
            run(engine_path, seed, Path(tmp))
    with TemporaryDirectory() as tmp:
        run_extended_features(engine_path, Path(tmp))
