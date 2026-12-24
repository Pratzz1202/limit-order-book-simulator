"""Independent accounting from individual fills, parity and experiment integrity."""

import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from run_strategies import CONFIG, POLICIES, run, session
from summarize_strategies import compare, read, summarize

BINARY = Path(sys.argv.pop(1)).resolve()
SETTINGS = json.loads((CONFIG / "priority.json").read_text())


class Strategies(unittest.TestCase):
    def test_reconcile(self):
        args = [BINARY, "map", 1, 3, 3, 1, 1, 50, 100, 100, 100, 0, 0, 1, "S4"]
        process = subprocess.run(list(map(str, args)), text=True, capture_output=True, check=True)
        row = json.loads(process.stdout)
        cash = q = fees = decisions = fills = 0
        for line in process.stderr.splitlines():
            fields = line.split(",")
            if fields[0] == "fill":
                _, _, time, qty, price, role = fields
                qty = int(qty)
                q += qty
                self.assertLessEqual(abs(q), 100)
                fee = abs(qty) * (300 if role == "2" else 0)
                cash -= qty * int(price) + fee
                fees += fee
                fills += 1
            else:
                decisions += 1
        self.assertGreater(fills, 0)
        self.assertEqual((cash, q, fees, decisions), (row["cash"], row["position"], row["fees"], 600))

    def test_backends(self):
        def simulate(backend):
            return session(BINARY, backend, "calm", 4, 2, "base", [50, 100, 100, 100],
                           [20000, 30000], POLICIES + ("improve", "background"))

        out = simulate("map")
        self.assertEqual(out, simulate("flat"))
        self.assertEqual(out, simulate("ladder"))
        self.assertEqual(out["results"][-1]["requests"], 0)
        self.assertEqual(out["results"][-1]["cash"], 0)
        # At a zero and full block probability, opposite sides must act differently.
        block = session(BINARY, "map", "calm", 3, 1, "base", [0] * 4,
                        [0, 1000000], ["random"])["results"][0]
        self.assertEqual((block["withheld_bid"], block["withheld_ask"]), (0, 100))

    def test_pairing(self):
        a = dict(cash=1000, square_ns=4, decisions=100, fees=0, filled=5, liquidated=0, position=0)
        b = dict(a, cash=0, square_ns=1, vs_A=1, filled=0)
        groups = {(1, "up"): {"A": a, "B": b}, (1, "down"): {"A": a, "B": b}}
        result = compare(groups, ("A", "B"), 1, dict(SETTINGS, bootstrap_draws=10), True)
        self.assertEqual((result["seeds"], result["sessions"], result["changed"]), (1, 2, 2))
        self.assertEqual((result["cash_cents"], result["delta_q2"], result["charge_cents"]), (1, 3, 0))
        b["position"] = -1
        self.assertIsNone(compare(groups, ("A", "B"), 1, SETTINGS, False)["cash_cents"])

    def test_manifest(self):
        cfg = json.loads((CONFIG / "strategies.json").read_text())
        cfg.update(seconds=1, development=[1, 1], test=[2, 2])
        settings = dict(SETTINGS, bootstrap_draws=10, delays_us={"base": [50, 100, 100, 100]})
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()):
            dest = Path(tmp) / "raw"
            with self.assertRaises(ValueError):
                run(BINARY, "map", dict(cfg, test=[1, 2]), settings, dest, 1)
            run(BINARY, "map", cfg, settings, dest, 2)
            summarize(dest, Path(tmp) / "summary")
            manifest, _ = read(dest)
            self.assertEqual(manifest["sessions"], 4 * (1 + 11 + 9 + 9))
            with (dest / "sessions.jsonl").open("a") as f:
                f.write("\n")
            with self.assertRaises(ValueError):
                read(dest)


if __name__ == "__main__":
    unittest.main()
