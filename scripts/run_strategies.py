"""Replay matched sessions. Calibrate random withholding on disjoint development seeds."""

import argparse
import hashlib
import json
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONFIG = ROOT / "config/market-making"
REGIMES = ("calm", "volatile", "up", "down")
POLICIES = ("S1", "S2", "S3", "S4", "S5", "keep", "reset", "filter", "random")


def validate(row, seconds):
    duration = seconds * 10**9 + 50_000_000
    if row["decisions"] != 200 * seconds or row["cuts"] != sum(row[k] for k in ("keep", "reset", "rejoin")):
        raise ValueError("decision count")
    if row["fees"] != 300 * row["liquidated"] or row["filled"] != row["bought"] + row["sold"]:
        raise ValueError("fees or maker volume")
    if abs(row["bought"] - row["sold"]) != row["liquidated"] + abs(row["position"]):
        raise ValueError("inventory")
    if row["maker"] + row["mtm"] + row["exit"] - row["fees"] != row["equity"]:
        raise ValueError("ledger reconciliation")
    if not row["position"] and row["cash"] != row["equity"]:
        raise ValueError("terminal cash")
    if row["peak"] > 100 or row["filled"] > row["accepted"] or row["uptime_ns"] > 2 * duration:
        raise ValueError("exposure")
    if row["square_ns"] * duration < row["q_ns"] ** 2:
        raise ValueError("risk time integrals")
    for h in (1, 5, 10):
        if not 0 <= row[f"shares_{h}"] <= row["filled"]:
            raise ValueError("markout coverage")


def session(binary, backend, regime, seed, seconds, profile, delays, chance, policies):
    args = [binary, backend, REGIMES.index(regime), seed, seconds, int(profile != "no_overlay"),
            int(profile != "no_adverse"), *delays, *chance, 0, *policies]
    raw = subprocess.check_output(list(map(str, args)), text=True)
    rows = [json.loads(line) for line in raw.splitlines()]
    if [r["policy"] for r in rows] != list(policies):
        raise ValueError("incomplete session")
    for r in rows:
        validate(r, seconds)
    return dict(profile=profile, regime=regime, seed=seed, results=rows)


def calibration(rows):
    values = [row["results"][0] for row in rows]
    n = sum(r["decisions"] for r in values) // 2
    return [round(1_000_000 * sum(r["withheld_" + side] for r in values) / n)
            for side in ("bid", "ask")]


def seeds(bounds):
    lo, hi = bounds
    if not 0 <= lo <= hi <= 1_000_000:
        raise ValueError("invalid seed range")
    return range(lo, hi + 1)


def run(binary, backend, cfg, settings, folder, jobs):
    dev, test = seeds(cfg["development"]), seeds(cfg["test"])
    if dev[-1] >= test[0]:
        raise ValueError("development and test must be separate and ordered")
    if settings["costs_per_share"]["base"] != [0, 300]:
        raise ValueError("unexpected native fee schedule")
    delays = settings["delays_us"]
    profiles = {"base": POLICIES + ("improve", "background"), "no_overlay": POLICIES,
                "no_adverse": POLICIES}
    profiles.update({k: ("S2", "S4", "S5") for k in delays if k != "base"})
    folder.mkdir(parents=True, exist_ok=False)

    def trial(task):
        profile, seed, regime, chance, policies = task
        return session(binary, backend, regime, seed, cfg["seconds"], profile,
                       delays.get(profile, delays["base"]), chance, policies)

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        training = list(pool.map(trial, (("development", s, r, (0, 0), ("S5",))
                                         for s in dev for r in REGIMES)))
        chance = calibration(training)
        print("Development withholding (ppm)", chance, flush=True)
        manifest = dict(config=cfg, settings=settings, backend=backend, random_ppm=chance,
                        binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest())
        digest = hashlib.sha256()
        runs = 0
        with (folder / "sessions.jsonl").open("wb") as stream:
            def record(row):
                nonlocal runs
                line = json.dumps(row, sort_keys=True, separators=(",", ":")).encode() + b"\n"
                stream.write(line)
                digest.update(line)
                runs += len(row["results"])

            for row in training:
                record(row)
            for profile, policies in profiles.items():
                for row in pool.map(trial, ((profile, s, r, chance, policies)
                                            for s in test for r in REGIMES)):
                    record(row)
                print(profile, "complete", runs, flush=True)
        manifest.update(sessions=runs, sessions_sha256=digest.hexdigest())
        (folder / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build-mm/strategy_study"))
    parser.add_argument("--backend", choices=("map", "flat", "ladder"), default="map")
    parser.add_argument("--config", type=Path, default=CONFIG / "strategies.json")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    run(args.binary.resolve(), args.backend, json.loads(args.config.read_text()),
        json.loads((CONFIG / "priority.json").read_text()), args.out, args.jobs)
