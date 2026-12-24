"""Check the session matrix, then pair by seed before computing uncertainty."""

import argparse
import csv
import hashlib
import json
import random
import statistics
from collections import defaultdict
from pathlib import Path

from run_market_making import percentile
from run_strategies import POLICIES, REGIMES, calibration, seeds, validate


def ratio(a, b):
    return round(a / b, 8) if b else None


def describe(rows, duration):
    def total(key):
        return sum(r[key] for r in rows)

    count = len(rows)
    decisions = total("decisions")
    observed = decisions // 2 - total("invalid")
    incomplete = sum(bool(r["position"]) for r in rows)
    result = dict(sessions=count, incomplete=incomplete, no_fills=sum(not r["filled"] for r in rows),
                  cash_cents=ratio(total("cash"), count * 1000) if not incomplete else None,
                  cash_cents_per_decision=ratio(total("cash"), decisions * 1000) if not incomplete else None,
                  mean_q2=ratio(total("square_ns"), count * duration),
                  mean_abs_q=ratio(total("abs_ns"), count * duration),
                  mean_variance=ratio(sum(r["square_ns"] * duration - r["q_ns"]**2 for r in rows),
                                      count * duration**2),
                  peak=max(r["peak"] for r in rows),
                  max_drawdown_cents=max(r["drawdown"] for r in rows) / 1000,
                  uptime=ratio(total("uptime_ns"), 2 * count * duration),
                  fill_rate=ratio(total("filled"), total("accepted")),
                  withheld=ratio(total("withheld_bid") + total("withheld_ask"), decisions),
                  mean_spread_ticks=ratio(total("spread"), observed),
                  mean_depth_per_side=ratio(total("depth"), 2 * observed),
                  mean_squared_jump_ticks=ratio(total("squared_half_ticks"), 4 * total("moves")),
                  empty_fraction=ratio(total("invalid_ns"), count * duration))
    for key in ("maker", "exit", "mtm", "fees"):
        result[key + "_cents"] = ratio(total(key), count * 1000)
    for key in ("decisions", "posts", "pulls", "cuts", "keep", "rejoin", "reset", "unknown", "venue_cuts",
                "reprice", "rounded", "clipped", "invalid", "unready", "desired", "remaining", "accepted",
                "filled", "late", "stale", "requests", "rejected", "crossed", "unfilled", "cap_ns", "high_ns"):
        result[key] = total(key)
    for field in ("wait_p50_ns", "wait_p90_ns"):
        sample = [r[field] for r in rows if r[field] >= 0]
        result["median_session_" + field] = statistics.median(sample) if sample else None
    for h in (1, 5, 10):
        shares = total(f"shares_{h}")
        result[f"covered_{h}s"] = shares
        for label in ("gross", "drift"):
            result[f"{label}_{h}s_cents"] = ratio(total(f"{label}_{h}"), shares * 1000)
    for bucket in ("adverse_", "other_"):
        result[bucket + "orders"] = total(bucket + "orders")
        result[bucket + "next_favorable"] = ratio(total(bucket + "favorable"), total(bucket + "moves"))
        result[bucket + "fill_1s"] = ratio(total(bucket + "first_fills"), total(bucket + "orders"))
        result[bucket + "drift_1s_cents"] = ratio(total(bucket + "drift_sum"), total(bucket + "drifts") * 1000)
    return result


def compare(groups, pair, duration, settings, intervals):
    a, b = pair
    differences = defaultdict(list)
    changed = differing_cash = decisions = incomplete = 0
    fees = settings["costs_per_share"]
    totals = dict.fromkeys(fees, 0)
    for (seed, _), policies in groups.items():
        x, y = policies[a], policies[b]
        delta = x["cash"] - y["cash"]
        incomplete += bool(x["position"] or y["position"])
        differing_cash += delta != 0
        changed += x["vs_" + b] if "vs_" + b in x else y["vs_" + a]
        decisions += x["decisions"]
        differences[seed].append((delta, x["square_ns"] - y["square_ns"]))
        for label, (maker, taker) in fees.items():
            totals[label] += (delta + x["fees"] - y["fees"] - maker * (x["filled"] - y["filled"])
                              - taker * (x["liquidated"] - y["liquidated"]))
    result = dict(contrast=a + "-" + b, sessions=len(groups), seeds=len(differences),
                  incomplete=incomplete, decisions=decisions, changed=changed,
                  action_fraction=ratio(changed, decisions), cash_changed=None, cash_cents=None,
                  low=None, high=None, median=None, p05=None, worst=None, delta_q2=None,
                  q2_low=None, q2_high=None, **{k + "_cents": None for k in fees})
    by_seed = [tuple(map(sum, zip(*values))) for values in differences.values()]
    n = len(groups)
    result["delta_q2"] = ratio(sum(r[1] for r in by_seed), n * duration)
    if incomplete:
        return result
    outcomes = [cash / 1000 for group in differences.values() for cash, _ in group]
    result.update(cash_changed=differing_cash, cash_cents=ratio(sum(r[0] for r in by_seed), n * 1000),
                  median=statistics.median(outcomes), p05=percentile(outcomes, .05), worst=min(outcomes))
    result.update({k + "_cents": ratio(total, n * 1000) for k, total in totals.items()})
    if intervals:
        rng = random.Random(settings["bootstrap_seed"])
        cash_draws, risk_draws = [], []
        for _ in range(settings["bootstrap_draws"]):
            sample = rng.choices(by_seed, k=len(by_seed))
            cash_draws.append(sum(row[0] for row in sample))
            risk_draws.append(sum(row[1] for row in sample))
        for key, p in (("low", .025), ("high", .975)):
            result[key] = ratio(percentile(cash_draws, p), 1000 * n)
            result["q2_" + key] = ratio(percentile(risk_draws, p), duration * n)
    return result


def read(folder):
    manifest = json.loads((folder / "manifest.json").read_text())
    cfg, settings = manifest["config"], manifest["settings"]
    raw = (folder / "sessions.jsonl").read_bytes()
    if hashlib.sha256(raw).hexdigest() != manifest["sessions_sha256"]:
        raise ValueError("trial digest mismatch")
    matrix = defaultdict(dict)
    training = []
    profiles = {"base": POLICIES + ("improve", "background"), "no_overlay": POLICIES,
                "no_adverse": POLICIES, "development": ("S5",)}
    profiles.update({k: ("S2", "S4", "S5") for k in settings["delays_us"] if k != "base"})
    expected = {(p, s, r) for p in profiles for s in seeds(cfg["development" if p == "development" else "test"])
                for r in REGIMES}
    runs = 0
    for line in raw.splitlines():
        group = json.loads(line)
        p, s, r = group["profile"], group["seed"], group["regime"]
        if (p, s, r) not in expected or tuple(x["policy"] for x in group["results"]) != profiles[p]:
            raise ValueError("unexpected session")
        expected.remove((p, s, r))
        runs += len(group["results"])
        for row in group["results"]:
            validate(row, cfg["seconds"])
        if p == "development":
            training.append(group)
        else:
            matrix[p][s, r] = {x["policy"]: x for x in group["results"]}
    if expected or runs != manifest["sessions"] or calibration(training) != manifest["random_ppm"]:
        raise ValueError("incomplete matrix or calibration mismatch")
    return manifest, matrix


def summarize(folder, out):
    manifest, matrix = read(folder)
    cfg, settings = manifest["config"], manifest["settings"]
    duration = cfg["seconds"] * 10**9 + 50_000_000
    performance, contrasts = [], []
    for profile, group in matrix.items():
        for regime in (("pooled", *REGIMES) if profile == "base" else ("pooled",)):
            rows = {k: v for k, v in group.items() if regime == "pooled" or k[1] == regime}
            policies = next(iter(rows.values()))
            for name in policies:
                stats = describe([v[name] for v in rows.values()], duration)
                performance.append(dict(profile=profile, regime=regime, policy=name, **stats))
            for pair in [cfg["primary"], *cfg["comparisons"]]:
                if all(k in policies for k in pair):
                    intervals = regime == "pooled" and (profile == "base" or pair == cfg["primary"])
                    stats = compare(rows, pair, duration, settings, intervals)
                    contrasts.append(dict(profile=profile, regime=regime, **stats))
    out.mkdir(parents=True, exist_ok=False)
    for name, rows in (("policies", performance), ("contrasts", contrasts)):
        with (out / (name + ".csv")).open("w", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=list(rows[0]), lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    summarize(args.folder, args.out)
