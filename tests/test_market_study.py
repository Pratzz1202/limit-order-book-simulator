"""Known queue positions, markout signs, date separation and calendar controls."""

import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from measure_flow import NS, Window, day_rates
from queue_study import Join, Tracker, WEIGHTS, advance, markouts, study
from session_rates import sessions, evaluate


class MarketStudyTest(unittest.TestCase):
    def test_cancellations_and_identified_fills(self):
        j = Join(2, 100, 5, 10)
        j.update(1, 3, 10, 25)
        j.update(3, 3, 10, 15)  # New order canceled behind us.
        self.assertEqual((j.lower, j.ahead, j.upper), (0, 10, 10))
        j.update(4, 1, 10, 5)
        self.assertTrue(j.early)
        self.assertEqual(j.update(4, 2, 3, 2), "fill")
        j = Join(2, 100, 5, 10)
        j.update(1, 3, 10, 25)
        j.update(3, 1, 10, 15)  # Original order canceled ahead.
        self.assertEqual((j.lower, j.ahead, j.upper), (0, 0, 10))
        self.assertEqual(j.update(4, 2, 1, 14), "fill")
        other = Join(2, 100, 5, 10)
        other.update(1, 3, 5, 20)
        self.assertEqual(other.update(4, 3, 1, 19), "conflict")

    def test_cancellation_side_and_overlapping_joins(self):
        for weight in WEIGHTS.values():
            self.assertEqual(advance(0, 12, 4, weight), 0)
            self.assertEqual(advance(12, 12, 4, weight), 8)
        self.assertAlmostEqual(advance(3, 12, 4, float), 2)
        tracker = Tracker()
        tracker.event(1, 1, 100, 1, 2, 5, 15, True)
        tracker.event(2, 1, 100, 1, 3, 5, 20, True)
        tracker.event(3, 1, 100, 3, 1, 10, 10)
        self.assertEqual(tracker.observations, 2)
        self.assertAlmostEqual(tracker.errors["linear"], 10 / 3)
        tracker.event(4, 1, 100, 4, 3, 2, 8)
        self.assertEqual(tracker.summary()["orders"]["conflict"], 2)
        self.assertEqual(tracker.summary()["conflict_makers"], 1)
        self.assertEqual(tracker.summary()["orders"]["open_at_end"], 0)

    def test_count_conflicts_and_lost_visibility(self):
        # Two separate resting bids. A later execution contradicts simple FIFO.
        m = [["34200", 1, 1, 18, 100, 1], ["34201", 1, 2, 16, 100, 1],
             ["34202", 4, 2, 16, 100, 1], ["34203", 1, 3, 10, 100, 1]]
        m.extend(["34204", 1, i+3, 10, 100+i, 1] for i in range(1, 11))
        books = []
        bids = [(100-i, 18) for i in range(10)]
        for i, event in enumerate(m):
            if i < 4:
                bids[0] = (100, [18, 34, 18, 28][i])
            else:
                bids = [(event[4], 10)] + bids[:9]
            books.append([v for j, (p, q) in enumerate(bids) for v in (200+j, 1, p, q)])
        result = study(m, books)
        self.assertEqual(result["orders"], {"tracked": 2, "conflict": 1,
                                            "left_window": 1, "open_at_end": 0})
        self.assertEqual(result["fifo_conflicts"][0]["ahead"], 18)
        self.assertEqual(result["markouts"]["all_visible"]["1"]["messages"], 1)

    def test_markout_uses_last_quote_at_target_and_censors_end(self):
        t = [0, NS, 2 * NS, 2 * NS, 3 * NS]
        mids = [20000, 19900, 19800, 19600, 40000]
        for side in (-1, 1):
            result = markouts(t, mids, [(1, side, 10000 - side*100, 5), (4, side, 300, 1)], 1)
            self.assertEqual(result["shares"], 5)
            self.assertEqual(result["edge_cents"], 1)
            self.assertEqual(result["markout_cents"], 1 - 2 * side)

    def test_calendar_and_frozen_profile(self):
        row = dict(timestamp="2021-05-03 13:30:00+00:00", trade_count="2")
        self.assertEqual(sessions([row]), ({}, ["2021-05-03"]))
        with self.assertRaises(ValueError):
            sessions([row, row])
        result = evaluate({"a": [10, 1], "b": [10, 1], "c": [1, 10]}, 1)
        self.assertEqual(result["improved"], 1)
        self.assertLess(result["nats_per_trade"]["c"], 0)

    def test_later_dates_cannot_reuse_the_training_pair(self):
        def windows(*args):
            w = Window(0, 10*NS)
            w.exposure = [NS]*3
            w.counts = {"execute": [1, 2, 3]}
            return "", w, w

        with TemporaryDirectory() as tmp, patch("measure_flow.checked_windows", windows):
            def pair(symbol, day):
                paths = [Path(tmp) / f"{symbol}_2021-05-{day}_34200000_57600000_{kind}_10.csv"
                         for kind in ("message", "orderbook")]
                for path in paths:
                    path.write_text(path.name)
                return paths

            a, b, c = pair("AAPL", "03"), pair("AAPL", "04"), pair("GOOG", "05")
            result = day_rates([a, b], None)
            self.assertEqual(result["dates"]["2021-05-04"]["rates"]["execute"]["train_counts"], [2, 4, 6])
            for pairs in ([a, c], [b, a], [a, a]):
                with self.assertRaises(ValueError):
                    day_rates(pairs, None)
            b[1].write_bytes(a[1].read_bytes())
            with self.assertRaises(ValueError):
                day_rates([a, b], None)


if __name__ == "__main__":
    unittest.main()
