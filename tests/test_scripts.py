"""Unit and integration tests for Python utility scripts."""

import importlib.util
import json
import math
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts"
sys.path.insert(0, str(SCRIPTS))

import check_layering
import lobtools
import merge_shards


class ScriptsTest(unittest.TestCase):
    def test_latency_digest_validation_and_dotfile_shards(self):
        d = lobtools.LatencyDigest(100)
        for _ in range(98):
            d.add(10)
        d.add(200)
        d.add(200)
        for bad in (-1, math.nan, math.inf, -math.inf):
            with self.assertRaises(ValueError):
                d.add(bad)
        self.assertEqual(d.count, 100)
        self.assertEqual(d.total, 1380.0)
        self.assertEqual(d.percentiles([0.5, 0.99]), {0.5: 10.0, 0.99: 200.0})

        with TemporaryDirectory() as tmp:
            p = Path(tmp) / ".hidden"
            (Path(tmp) / ".t0.hidden").write_text("seq,ns\n1,5\n")
            (Path(tmp) / ".t1.hidden").write_text("seq,ns\n2,6\n")
            self.assertEqual(len(lobtools.find_latency_files(str(p), threads=2)), 2)

    def test_merge_shards_atomic_and_samefile_safe(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            single = root / "quotes.csv"
            single.write_text("seq,v\n1,a\n")
            res = subprocess.run(
                [sys.executable, str(SCRIPTS / "merge_shards.py"), "--input", str(single),
                 "--out", str(single)],
                capture_output=True, text=True, check=True,
            )
            self.assertEqual(single.read_text(), "seq,v\n1,a\n")
            self.assertIn("copied", res.stdout)

            base = root / "trades.csv"
            (root / "trades.t0.csv").write_text("seq,v\n5,a\n2,b\n")
            (root / "trades.t1.csv").write_text("seq,v\n3,c\n")
            out = root / "merged.csv"
            out.write_text("PRESERVE\n")
            self.assertFalse(merge_shards.merge_by_seq(
                [str(root / "trades.t0.csv"), str(root / "trades.t1.csv")], str(out)
            ))
            self.assertEqual(out.read_text(), "PRESERVE\n")

            (root / "trades.t1.csv").write_text("seq,other\n3,c\n")
            with self.assertRaises(ValueError):
                merge_shards.concat_files(
                    [str(root / "trades.t0.csv"), str(root / "trades.t1.csv")], str(out)
                )

    def test_run_config_and_itch_conversion(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            itch_csv = root / "itch.csv"
            itch_csv.write_text(
                "timestamp,type,order_id,side,price,qty,symbol,new_order_id,new_price,new_qty,owner\n"
                "34200000000000,A,1,B,1000500,10,AAPL,,,,MM1\n"
                "34201000000000,A,2,S,1000500,4,AAPL,,,,MM2\n"
                "34202000000000,E,1,,1000500,3,AAPL,,,,\n"
                "34203000000000,U,1,,,5,AAPL,3,1001000,5,\n"
                "34204000000000,D,3,,,0,AAPL,,,,\n"
            )
            feed = root / "feed.txt"
            subprocess.run(
                [sys.executable, str(SCRIPTS / "convert_itch_to_engine.py"),
                 "--input", str(itch_csv), "--out", str(feed), "--decimals", "4"],
                check=True,
            )
            text = feed.read_text()
            self.assertIn("09:30:00 LIMIT BUY 100.0500 10 id=1 symbol=AAPL owner=MM1", text)
            self.assertIn("09:30:03 CANCEL id=1 symbol=AAPL", text)
            self.assertIn("09:30:03 LIMIT BUY 100.1000 5 id=3 symbol=AAPL owner=MM1", text)

            # Overflowing 32-bit ID must fail cleanly.
            bad_itch = root / "bad_itch.csv"
            bad_itch.write_text("timestamp,type,order_id,side,price,qty\n34200000000000,A,3000000000,B,1000000,1\n")
            bad_res = subprocess.run(
                [sys.executable, str(SCRIPTS / "convert_itch_to_engine.py"),
                 "--input", str(bad_itch), "--out", str(root / "bad.txt")],
                capture_output=True, text=True,
            )
            self.assertNotEqual(bad_res.returncode, 0)

            # Empty JSON/YAML must fail cleanly, and empty string paths normalize to '-'.
            empty_json = root / "null.json"
            empty_json.write_text("null")
            null_res = subprocess.run(
                [sys.executable, str(SCRIPTS / "run_config.py"), "--config", str(empty_json),
                 "--engine", str(ENGINE)],
                capture_output=True, text=True,
            )
            self.assertEqual(null_res.returncode, 2)

            cfg = root / "cfg.json"
            cfg.write_text(json.dumps({
                "input": str(feed),
                "tick_scale": 10000,
                "trades_csv": "",
                "quotes_csv": str(root / "quotes.csv"),
                "events_csv": str(root / "events.csv"),
                "latency_csv": "",
                "run_meta": str(root / "meta.json"),
            }))
            subprocess.run(
                [sys.executable, str(SCRIPTS / "run_config.py"), "--config", str(cfg),
                 "--engine", str(ENGINE)],
                stdout=subprocess.DEVNULL, check=True,
            )
            self.assertTrue((root / "quotes.csv").is_file())
            meta = json.loads((root / "meta.json").read_text())
            self.assertEqual(meta["parse_rejects"], 0)

    def test_check_layering_and_plot_spread_guard(self):
        self.assertEqual(check_layering.layer_of("src/main.cpp"), "runtime")
        if importlib.util.find_spec("pandas") and importlib.util.find_spec("matplotlib"):
            with TemporaryDirectory() as tmp:
                q = Path(tmp) / "quotes.csv"
                q.write_text("seq,best_bid\n1,100\n")
                res = subprocess.run(
                    [sys.executable, str(SCRIPTS / "plot_spread_hist.py"),
                     "--quotes", str(q), "--out", str(Path(tmp) / "p.png"), "--no-show"],
                    capture_output=True, text=True,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("missing 'spread' column", res.stderr)


if __name__ == "__main__":
    ENGINE = Path(sys.argv.pop(1)).resolve()
    unittest.main()
