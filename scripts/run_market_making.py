"""Paired one-decision experiments. The native driver only emits integer trial records."""

import argparse
import csv
import hashlib
import json
import math
import random
import statistics
import subprocess
import tempfile
from collections import defaultdict
from itertools import islice, product
from pathlib import Path

ARMS = "KZRPU"
CENT = 1000
WINDOW = 1_050_000_000
PRIMARY = ("calm", 0, 40)


def validate(row, fees):
    if row["position"] != row["side"] * (row["inventory"] + row["filled"] - row["exit_shares"]):
        raise ValueError("inventory conservation")
    if row["fees"] != row["filled"] * fees[0] + row["exit_shares"] * fees[1]:
        raise ValueError("fee reconciliation")
    if row["maker_edge"] + row["exit_edge"] + row["mtm"] - row["fees"] != row["equity"]:
        raise ValueError("equity reconciliation")
    if not row["position"] and row["cash"] != row["equity"]:
        raise ValueError("terminal cash")
    if row["peak"] > 100 or row["filled"] > row["accepted"] or row["uptime_ns"] > WINDOW:
        raise ValueError("exposure or volume")
    if row["square_ns"] * WINDOW < row["inventory_ns"] ** 2:
        raise ValueError("negative time-weighted variance")
    for h in (1, 5, 10):
        if not 0 <= row[f"shares_{h}"] <= row["filled"]:
            raise ValueError("markout coverage")


def read_groups(binary, backend, mode, start, count, delays, fees, adverse, primary):
    cmd = [binary, backend, mode, start, count, *delays, *fees, int(adverse), int(primary)]
    regimes = ("calm",) if primary else ("calm", "volatile", "up", "down")
    expected = set(product(range(start, start + count), regimes, (1, -1),
                           (0,) if primary else (0, 40), (40,) if primary else (0, 40, 80)))
    with tempfile.TemporaryFile(mode="w+", encoding="ascii", newline="") as stream:
        subprocess.run(list(map(str, cmd)), stdout=stream, check=True)
        stream.seek(0)
        data = csv.DictReader(stream)
        while group := list(islice(data, len(ARMS))):
            if "".join(r["arm"] for r in group) != ARMS:
                raise ValueError("incomplete paired comparison")
            runs = {}
            for raw in group:
                row = {k: v if k in ("arm", "regime") else int(v) for k, v in raw.items()}
                validate(row, fees)
                runs[row["arm"]] = row
            keys = {tuple(r[k] for k in ("seed", "regime", "side", "ahead", "inventory"))
                    for r in runs.values()}
            if len(keys) != 1 or not keys <= expected:
                raise ValueError("mismatched, unexpected or repeated trial")
            expected.difference_update(keys)
            yield runs
    if expected:
        raise ValueError("incomplete run matrix")


def percentile(values, fraction):
    if not values:
        return None
    ordered = sorted(values)
    return ordered[max(0, math.ceil(len(values) * fraction) - 1)]


def describe(rows):
    n = len(rows)

    def total(key):
        return sum(r[key] for r in rows)

    def ratio(a, b):
        return round(a / b, 6) if b else None

    waits = [r[k] for r in rows for k in ("wait1_ns", "wait2_ns") if r[k] >= 0]
    complete = all(r["position"] == 0 for r in rows)
    result = {
        "runs": n, "incomplete": sum(bool(r["position"]) for r in rows),
        "cash_cents": ratio(total("cash"), n * CENT) if complete else None,
        "opportunities_filled": sum(r["filled"] > 0 for r in rows),
        "volume_fill_rate": ratio(total("filled"), total("accepted")),
        "uptime": ratio(total("uptime_ns"), n * WINDOW),
        "mean_q2": ratio(total("square_ns"), n * WINDOW),
        "mean_abs_q": ratio(total("absolute_ns"), n * WINDOW),
        "mean_variance": ratio(sum(r["square_ns"] * WINDOW - r["inventory_ns"] ** 2 for r in rows),
                               n * WINDOW ** 2),
        "peak_shares": max(r["peak"] for r in rows),
        "max_drawdown_cents": max(r["drawdown"] for r in rows) / CENT,
        "wait_p50_ns": percentile(waits, .5), "wait_p90_ns": percentile(waits, .9),
        "invalid_mark_runs": sum(bool(r["invalid_ns"]) for r in rows),
        "background_exceptions": sum(bool(r["crossed"] or r["missing"]) for r in rows),
    }
    for k in ("maker_edge", "exit_edge", "mtm", "fees"):
        result[k + "_cents"] = ratio(total(k), n * CENT)
    for k in ("cuts", "stale", "clamped", "late", "rejected", "canceled_unfilled", "gap_takers",
              "filled", "accepted", "cap_ns", "high_ns", "missing", "crossed"):
        result[k] = total(k)
    for h in (1, 5, 10):
        shares = total(f"shares_{h}")
        gross = total(f"gross_{h}")
        result[f"markout_{h}s"] = {
            "shares": shares, "cents_per_share": ratio(gross, CENT * shares),
            "drift_cents_per_share": ratio(gross - total(f"edge_{h}"), CENT * shares),
        }
    return result


def compare(pairs, contrast, cfg, bootstrap=False, fees=None):
    a, b = contrast
    if any(r[k]["position"] for r in pairs for k in contrast):
        return {"status": "incomplete liquidation", "runs_per_arm": len(pairs)}

    def cash(row):
        if fees is None:
            return row["cash"]
        return row["cash"] + row["fees"] - row["filled"] * fees[0] - row["exit_shares"] * fees[1]

    grouped = defaultdict(list)
    for p in pairs:
        grouped[p[a]["seed"]].append((cash(p[a]) - cash(p[b]),
                                      p[a]["square_ns"] - p[b]["square_ns"]))
    # Pair before averaging. All reflected sides of one seed stay together.
    groups = [[statistics.fmean(x) for x in zip(*values)] for values in grouped.values()]
    money = [p[0] / CENT for p in groups]
    risk = [p[1] / WINDOW for p in groups]
    result = {
        "seeds": len(groups), "runs_per_arm": len(pairs),
        "cash_cents": round(statistics.fmean(money), 6),
        "mean_q2_delta": round(statistics.fmean(risk), 6),
        "different_cash_seeds": sum(x != 0 for x in money),
        "different_fill_seeds": len({p[a]["seed"] for p in pairs if p[a]["filled"] != p[b]["filled"]}),
        "median_cents": statistics.median(money), "p05_cents": percentile(money, .05),
        "worst_cents": min(money)
    }
    if bootstrap:
        rng = random.Random(cfg["bootstrap_seed"])
        draws = [[], []]
        for _ in range(cfg["bootstrap_draws"]):
            sample = rng.choices(groups, k=len(groups))
            for i, scale in enumerate((CENT, WINDOW)):
                draws[i].append(sum(x[i] for x in sample) / (len(groups) * scale))
        for name, values in zip(("cash_cents", "mean_q2_delta"), draws):
            result[name + "_interval"] = [round(percentile(values, p), 6) for p in (.025, .975)]
    return result


def experiments(cfg):
    for mode in ("fixed", "interactive"):
        yield mode, "base", True, False
        yield mode, "base", False, True
        for profile in cfg["delays_us"]:
            if profile != "base":
                yield mode, profile, True, True


def run(binary, backend, cfg_path, dest):
    config_bytes = cfg_path.read_bytes()
    cfg = json.loads(config_bytes)
    for key, width in (("delays_us", 4), ("costs_per_share", 2)):
        if "base" not in cfg[key] or any(len(v) != width or any(type(x) is not int for x in v)
                                          for v in cfg[key].values()):
            raise ValueError("invalid " + key)
    version = subprocess.check_output([binary, "--version"], text=True).strip()
    dest.mkdir(parents=True, exist_ok=False)
    summary = {"schema": 1, "build": version, "backend": backend, "settings": cfg,
               "config_sha256": hashlib.sha256(config_bytes).hexdigest(),
               "primary": {}, "sensitivity": {}, "runs": 0}
    digest = hashlib.sha256()
    cols = ["experiment", "regime", "ahead", "inventory", "contrast", "seeds",
            "runs_per_arm", "cash_cents", "mean_q2_delta", "different_cash_seeds",
            "different_fill_seeds", "median_cents", "p05_cents", "worst_cents", "status"]
    with (dest / "trials.jsonl").open("wb") as stream, (dest / "cells.csv").open("w", newline="") as cells:
        writer = csv.DictWriter(cells, fieldnames=cols, lineterminator="\n")
        writer.writeheader()
        for mode, profile, adverse, primary_only in experiments(cfg):
            name = f"{mode}/{profile}" + ("" if adverse else "/no_adverse")
            groups = defaultdict(list)
            for pair in read_groups(binary, backend, mode, cfg["first_seed"], cfg["seeds"],
                                    cfg["delays_us"][profile], cfg["costs_per_share"]["base"],
                                    adverse, primary_only):
                r = pair["K"]
                groups[(r["regime"], r["ahead"], r["inventory"])].append(pair)
                for row in pair.values():
                    record = json.dumps(dict(experiment=name, **row), separators=(",", ":")).encode() + b"\n"
                    stream.write(record)
                    digest.update(record)
                    summary["runs"] += 1
            for (regime, ahead, inventory), pairs in groups.items():
                for contrast in ("KR", "KZ", "ZR", "KP", "KU"):
                    stats = compare(pairs, contrast, cfg)
                    row = dict(experiment=name, regime=regime, ahead=ahead, inventory=inventory,
                               contrast=contrast, **stats)
                    writer.writerow(row)
            primary = groups[PRIMARY]
            if not primary_only:
                summary["primary"][mode] = {
                    "arms": {a: describe([p[a] for p in primary]) for a in ARMS},
                    "contrasts": {k: compare(primary, k, cfg, bootstrap=True)
                                  for k in ("KR", "KZ", "ZR", "KP", "KU")},
                }
            summary["sensitivity"][name] = {
                "KR": compare(primary, "KR", cfg),
                "gap_takers": sum(p["R"]["gap_takers"] for p in primary),
                "fee_KR_cents": {k: compare(primary, "KR", cfg, fees=v).get("cash_cents")
                                 for k, v in cfg["costs_per_share"].items()},
            }
            print(name, "complete", flush=True)
    summary["trials_sha256"] = digest.hexdigest()
    (dest / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True, allow_nan=False) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build-mm/market_making_study"))
    parser.add_argument("--config", type=Path, default=Path("config/market-making/priority.json"))
    parser.add_argument("--backend", choices=["map", "flat", "ladder"], default="map")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    run(args.binary.resolve(), args.backend, args.config, args.out)
