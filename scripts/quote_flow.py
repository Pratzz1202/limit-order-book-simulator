"""Sample changes at the best quotes and verify the emitted feed in the matching engine."""

import argparse
import csv
import json
import random
import shutil
import subprocess
from collections import Counter, defaultdict
from itertools import zip_longest
from pathlib import Path
from statistics import mean, median
from tempfile import TemporaryDirectory
from typing import NamedTuple

from feed_time import NS, clock, parse_ns
from measure_flow import END, SPLIT, START, band, digest

HALF_HOUR = 1800 * NS
SEEDS = (7, 42, 1202, 9913, 86753)


class Quote(NamedTuple):
    time: int
    prices: tuple  # ask, bid in cents
    sizes: tuple
    trade: bool = False

    @property
    def spread(self):
        return self.prices[0] - self.prices[1]


def read_quotes(messages, books):
    previous = None
    for msg, book in zip_longest(messages, books):
        if msg is None or book is None:
            raise ValueError("unpaired input")
        if book[:4] == previous:
            continue
        previous = book[:4]
        t = parse_ns(msg[0])
        ask, aq, bid, bq = map(int, book[:4])
        if ask % 100 or bid % 100:
            raise ValueError("this model requires whole-cent quotes")
        yield Quote(t, (ask // 100, bid // 100), (aq, bq), msg[1] == "4")


def side_changed(a, b):
    changed = [i for i in (0, 1) if (a.prices[i], a.sizes[i]) != (b.prices[i], b.sizes[i])]
    if len(changed) != 1:
        raise ValueError("expected exactly one changed side")
    return changed[0]


class Step(NamedTuple):
    wait: int
    side: int
    spread: int
    size: int
    increase: bool
    trade: bool

    def legal(self, state):
        if self.spread != state.spread:
            return True
        old = state.sizes[self.side]
        return self.size > old if self.increase else self.size < old


def state_key(q):
    return q.spread, band(q.sizes[0]), band(q.sizes[1])


def fit(training):
    pools = defaultdict(list)
    for a, b in zip(training, training[1:]):
        i = side_changed(a, b)
        step = Step(b.time - a.time, i, b.spread, b.sizes[i], b.sizes[i] > a.sizes[i], b.trade)
        if step.wait < 0 or (step.trade and (b.spread < a.spread or
                                            (b.spread == a.spread and step.increase))):
            raise ValueError("invalid training transition")
        pools[a.spread].append(step)
        pools[state_key(a)].append(step)
    if not pools:
        raise ValueError("insufficient training data")
    return pools


def draw(rng, pool, q, odds=1.0):
    if not pool:
        return None
    if odds == 1.0:
        candidate = rng.choice(pool)
        if candidate.legal(q):
            return candidate
        legal = [s for s in pool if s.legal(q)]
        return rng.choice(legal) if legal else None

    # Rejection sampling avoids scanning a large pool on every change.
    # The exact fallback uses the same weights even when few moves are legal.
    for _ in range(8):
        step = rng.choice(pool)
        if step.legal(q) and rng.random() * max(1, odds) < (odds if step.trade else 1):
            return step
    legal = [s for s in pool if s.legal(q)]
    weights = [odds if s.trade else 1 for s in legal]
    return rng.choices(legal, weights)[0] if legal else None


def generate(pools, seed_quote, count, seed, conditioned, odds=1.0, stop=None):
    rng = random.Random(seed)
    q = seed_quote._replace(time=START if stop is None else seed_quote.time, trade=False)
    path = [q]
    fallbacks = 0
    for _ in range(count):
        step = draw(rng, pools.get(state_key(q)), q, odds) if conditioned else None
        if step is None:
            fallbacks += int(conditioned)
            step = draw(rng, pools.get(q.spread), q, odds)
        if step is None:
            raise ValueError(f"no legal training transition at spread {q.spread}")
        if stop is not None and q.time + step.wait >= stop:
            break
        i = step.side
        px, qty = list(q.prices), list(q.sizes)
        px[i] = px[1 - i] + (step.spread if i == 0 else -step.spread)
        qty[i] = step.size
        q = Quote(q.time + step.wait, tuple(px), tuple(qty), step.trade)
        if px[1] <= 0 or q.time >= 57600 * NS:
            raise ValueError("generated path left the trading session or price grid")
        path.append(q)
    else:
        if stop is not None:
            raise ValueError("time block exceeded the simulation step limit")
    return path, fallbacks


def money(cents):
    return f"{cents//100}.{cents%100:02}"


def emit(path, stream):
    # One aggregate limit per side. For a price move, place its successor
    # before removing the old level. Only the final row represents the step.
    ids = [1, 2]
    seq = 0
    checks, trades = {}, {}
    for n, q in enumerate(path):
        ts = clock(q.time)
        for i in ((0, 1) if not n else (side_changed(path[n - 1], q),)):
            side = "SELL" if not i else "BUY"
            px, size = q.prices[i], q.sizes[i]
            prior = ids[i]
            moved = not n or px != path[n - 1].prices[i]
            if moved:
                seq += 1
                ids[i] = seq
                print(ts, "LIMIT", side, money(px), size, f"id={seq}", file=stream)
            if not n:
                continue
            seq += 1
            if q.trade:
                take = path[n - 1].sizes[i] - (0 if moved else size)
                print(ts, "MARKET", "BUY" if not i else "SELL", take, f"id={seq}", file=stream)
                trades[seq] = (money(path[n - 1].prices[i]), take, prior if i else seq, seq if i else prior)
            elif moved:
                print(ts, "CANCEL", f"id={prior}", file=stream)
            else:
                print(ts, "MODIFY", f"id={prior}", f"price={money(px)}", f"qty={size}", file=stream)
        checks[seq] = (ts, money(q.prices[0]), q.sizes[0], money(q.prices[1]), q.sizes[1])
    return seq, checks, trades


def verify(engine, folder, path):
    feed = folder / "orders.txt"
    with feed.open("w") as stream:
        count, checks, trades = emit(path, stream)
    subprocess.run([engine, feed, "--quotes-all", "--check-invariants-every", "1000",
                    "--latency-csv", "-"], cwd=folder, check=True, stdout=subprocess.DEVNULL)
    for name in ("events", "quotes", "trades"):
        with (folder / "data" / f"{name}.csv").open() as f:
            n = 0
            for n, r in enumerate(csv.DictReader(f), 1):
                seq = int(r["seq"])
                if name == "trades":
                    actual = r["price"], int(r["qty"]), int(r["buy_id"]), int(r["sell_id"])
                    if trades.pop(seq, None) != actual:
                        raise ValueError(f"fill mismatch at {seq}")
                elif seq != n or (name == "events" and r["status"] != "ACK"):
                    raise ValueError(f"unexpected {name} row at {n}")
                elif name == "quotes" and seq in checks:
                    actual = (r["timestamp"], r["best_ask"], int(r["ask_qty"]),
                              r["best_bid"], int(r["bid_qty"]))
                    if checks.pop(seq) != actual:
                        raise ValueError(f"quote mismatch at {seq}")
            if name != "trades" and n != count:
                raise ValueError(f"missing {name} rows")
    if checks or trades:
        raise ValueError("incomplete path")
    return feed


def distribution(path, stop=None):
    spread, depth, waits = Counter(), Counter(), Counter()
    for i, (a, b) in enumerate(zip(path, path[1:])):
        dt = b.time - a.time
        spread[a.spread] += dt
        for size in a.sizes:
            depth[size] += dt
        if stop is None or i > 0:
            waits[dt] += 1
    if stop is not None:
        # Exposure includes the final quote. Boundary gaps are censored waits.
        last = path[-1]
        spread[last.spread] += stop - last.time
        for size in last.sizes:
            depth[size] += stop - last.time
    return spread, depth, waits


def distance(a, b):
    """Integral of the absolute gap between two empirical CDFs."""
    na, nb = sum(a.values()), sum(b.values())
    if not na or not nb:
        raise ValueError("empty distribution")
    gap = area = prev = 0
    for x in sorted(a.keys() | b.keys()):
        area += (x - prev) * abs(gap)
        gap += a[x] * nb - b[x] * na
        prev = x
    return area / (na * nb)


def compare(path, reference, stop=None):
    spread, depth, wait = [distance(a, b) for a, b in zip(distribution(path, stop), reference)]
    return dict(spread_cents=round(spread, 5), depth_shares=round(depth, 5),
                wait_ms=round(wait / 1e6, 5), fills=sum(q.trade for q in path[1:]))


def execution_odds(changes):
    trades = sum(q.trade for q in changes)
    if trades == 0 or trades == len(changes):
        raise ValueError("need both executions and other changes to estimate odds")
    return trades / (len(changes) - trades)


def previous_odds(quotes, start):
    previous = [q for q in quotes if start - HALF_HOUR <= q.time < start]
    return execution_odds(previous)


def calibrate(train, test, pools, engine, folder):
    morning = execution_odds(train[1:])
    quotes = train + test
    rows = []
    for start in range(SPLIT, END, HALF_HOUR):
        stop = min(start + HALF_HOUR, END)
        prior = previous_odds(quotes, start)
        factor = prior / morning
        observed = [q for q in test if start <= q.time < stop]
        initial = next(q for q in reversed(quotes) if q.time < start)._replace(time=start, trade=False)
        reference = distribution([initial, *observed], stop)
        if not all(sum(c.values()) for c in reference):
            raise ValueError("insufficient changes in evaluation block")
        row = dict(start=clock(start), end=clock(stop), changes=len(observed),
                   executions=sum(q.trade for q in observed), multiplier=round(factor, 6),
                   previous_share=round(prior / (1 + prior), 8))
        for name, odds in (("frozen", 1.0), ("rolling", factor)):
            scores = []
            for seed in SEEDS:
                path, misses = generate(pools, initial, 1_000_000, f"{start}-{seed}", True, odds, stop)
                verify(engine, folder, path)
                score = compare(path, reference, stop)
                changes = len(path) - 1
                scores.append(dict(fallback=misses, changes=changes, share=score["fills"] / changes, **score))
            row[name] = {k: median(s[k] for s in scores) for k in scores[0]}
            row[name]["fills_by_seed"] = [s["fills"] for s in scores]
            row[name]["changes_by_seed"] = [s["changes"] for s in scores]
        rows.append(row)

    def error(row, name):
        share = row["previous_share"] if name == "previous" else row[name]["share"]
        return abs(share - row["executions"] / row["changes"])

    errors = {name: round(100 * mean(error(r, name) for r in rows), 5)
              for name in ("previous", "frozen", "rolling")}
    return dict(seeds=SEEDS, mae_percentage_points=errors, blocks=rows)


def run(args):
    subprocess.run([args.build / "lobster_depth", args.messages, args.orderbook],
                   check=True, stdout=subprocess.DEVNULL)
    with args.messages.open() as m, args.orderbook.open() as b:
        quotes = list(read_quotes(csv.reader(m), csv.reader(b)))
    if not quotes or quotes[0].time >= START or quotes[-1].time < END:
        raise ValueError("expected a complete regular session")
    train = [q for q in quotes if START <= q.time < SPLIT]
    test = [q for q in quotes if SPLIT <= q.time < END]
    pools = fit(train)
    report = {"sha256": [digest(args.messages), digest(args.orderbook)],
              "training_changes": len(train) - 1}
    with TemporaryDirectory() as work:
        folder = Path(work)
        (folder / "data").mkdir()
        engine = args.build.resolve() / "orderbook_simulator"
        if args.calibrate:
            report.update(calibrate(train, test, pools, engine, folder))
            return report
        reference = distribution(test)
        if not all(sum(counter.values()) for counter in reference):
            raise ValueError("insufficient test data")
        report.update(test_changes=len(test) - 1, test_fills=sum(q.trade for q in test[1:]),
                      training_vs_test=compare(train, reference), changes_per_path=args.events, runs=[])
        for seed in SEEDS:
            for conditioned in (False, True):
                path, fallback = generate(pools, train[0], args.events, seed, conditioned)
                feed = verify(engine, folder, path)
                if args.out and seed == 42 and conditioned:
                    with args.out.open("xb") as target, feed.open("rb") as source:
                        shutil.copyfileobj(source, target)
                report["runs"].append(dict(seed=seed, queues=conditioned, fallback=fallback,
                                           **compare(path, reference)))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("messages", type=Path)
    parser.add_argument("orderbook", type=Path)
    parser.add_argument("--build", default=Path("build"), type=Path)
    parser.add_argument("--events", type=int, help="fixed path length outside calibration (default 20000)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--calibrate", action="store_true", help="test lagged execution odds by half-hour")
    mode.add_argument("--out", type=Path, help="save the verified queue-conditioned seed 42 feed")
    args = parser.parse_args()
    if args.calibrate and args.events is not None:
        parser.error("--calibrate uses elapsed time and cannot take --events")
    if args.events is None:
        args.events = 20000
    if args.events < 1:
        parser.error("--events must be positive")
    try:
        print(json.dumps(run(args), indent=2))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{exc}\n")
