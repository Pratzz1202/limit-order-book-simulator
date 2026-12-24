"""Verify end-to-end parity, pairing, mirror symmetry, censoring and replay output."""

import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from run_market_making import compare, read_groups, run, validate


def check(ok, message):
    if not ok:
        raise AssertionError(message)


def main(binary):
    fees = [0, 300]
    for mode in ("fixed", "interactive"):
        def sample(backend, delays):
            return list(read_groups(binary, backend, mode, 7, 1, delays, fees, True, False))

        base = [50, 100, 100, 100]
        pairs = sample("map", base)
        check(pairs == sample("flat", base) == sample("ladder", base), "backend parity")
        check(pairs == sample("map", [1000, 100, 100, 100]), "precommitted edit used future feed")
        # With no latency the sequential and immediate resets must coincide.
        for pair in sample("map", [0, 0, 0, 0]):
            for k in ("cash", "square_ns", "filled", "uptime_ns", "maker_edge", "gross_10"):
                check(pair["R"][k] == pair["Z"][k], ("reset timing", k))

        by_key = {(p["K"]["regime"], p["K"]["side"], p["K"]["inventory"], p["K"]["ahead"]): p
                  for p in pairs}
        for (regime, side, inventory, ahead), group in by_key.items():
            other = by_key[({"up": "down", "down": "up"}.get(regime, regime), -side, inventory, ahead)]
            for arm, row in group.items():
                for k in ("cash", "filled", "gross_10", "square_ns", "fees", "first_fill_ns"):
                    check(row[k] == other[arm][k], ("mirror", mode, arm, k))
        row = dict(pairs[0]["K"])
        row["fees"] += 1
        try:
            validate(row, fees)
        except ValueError:
            pass
        else:
            raise AssertionError("accepted corrupted ledger")
        partial = dict(pairs[0], K=dict(pairs[0]["K"], position=1))
        check("cash_cents" not in compare([partial], "KR", {}), "partial exit ranked")

    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        cfg = json.loads((ROOT / "config/market-making/priority.json").read_text())
        cfg.update(seeds=1, first_seed=3, bootstrap_draws=10)
        config = folder / "config.json"
        config.write_text(json.dumps(cfg))
        for name in ("a", "b"):
            run(binary, "map", config, folder / name)
        for name in ("trials.jsonl", "cells.csv", "summary.json"):
            check((folder / "a" / name).read_bytes() == (folder / "b" / name).read_bytes(), name)
        result = json.loads((folder / "a/summary.json").read_text())
        trials = (folder / "a/trials.jsonl").read_bytes()
        check(result["runs"] == len(trials.splitlines()) == 600, "missing trial")
        check(result["trials_sha256"] == hashlib.sha256(trials).hexdigest(), "digest")
        try:
            run(binary, "map", config, folder / "a")
        except FileExistsError:
            pass
        else:
            raise AssertionError("overwrote existing run")
    check(subprocess.run([binary, "bad"], capture_output=True).returncode != 0, "bad arguments")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
