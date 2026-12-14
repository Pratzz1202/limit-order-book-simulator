"""Hand calculations for queue time, price moves and the held-out comparison."""

import math
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from measure_flow import BIN, END, NS, SPLIT, START, Window, collect, imbalance, price_score, rate_score


class FlowTest(unittest.TestCase):
    def test_price_changes(self):
        old = (10200, 80, 9900, 150)
        for new, delta in [
            ((10200, 75, 9900, 160), 15),
            ((10200, 80, 10000, 20), 20),
            ((10200, 80, 9800, 10), -150),
            ((10100, 40, 9900, 150), -40),
            ((10300, 15, 9900, 150), 80),
        ]:
            self.assertEqual(imbalance(old, new), delta)

    def test_split_and_ties(self):
        # First event at 13:00 belongs to test. The second sees the first's quantity.
        events = [
            ("34200", 1, 9900, 1, (10200, 100, 9900, 300)),
            ("34210.000000001", 1, 9900, 1, (10200, 100, 9900, 301)),
            ("46800", 4, 9900, 1, (10200, 100, 9900, 100)),
            ("46800", 2, 9900, 1, (10200, 100, 9900, 99)),
            ("46810", 1, 10100, -1, (10100, 200, 9900, 99)),
            ("46820", 5, 10100, -1, (10100, 200, 9900, 99)),
            ("57590", 3, 10100, -1, (10200, 100, 9900, 99)),
        ]
        messages = [[t, k, 1, 1, p, s] for t, k, p, s, _ in events]
        books = [e[-1] for e in events]
        train, test = collect(messages, books)
        self.assertEqual(train.exposure, [SPLIT - START, 1, SPLIT - START - 1])
        self.assertEqual(test.exposure, [END - SPLIT + BIN, END - SPLIT - BIN, 0])
        self.assertEqual(train.counts["add"], [0, 1, 0])
        self.assertEqual(test.counts, {"add": [0, 0, 0], "cancel": [1, 0, 0], "execute": [0, 0, 1]})
        self.assertEqual(test.flow[:3], [-202, -200, 0])
        self.assertEqual(test.fixed[:3], [-202, 0, 0])
        x, y = test.series("previous")
        self.assertEqual((len(x), x[0], y[0]), (1078, -202, -0.5))
        self.assertEqual(sum(test.move), -100)
        for m, b in [(messages[1:], books[1:]), (messages[:-1], books[:-1]), (messages, books[:-1])]:
            with self.assertRaises(ValueError):
                collect(m, b)

    def test_scores_use_frozen_rates_and_coefficients(self):
        train, test = Window(0, 3 * BIN), Window(0, 3 * BIN)
        train.exposure, test.exposure = [NS] * 3, [NS, NS, 2 * NS]
        train.counts["add"], test.counts["add"] = [1, 2, 3], [1, 1, 2]
        gain = (math.log(0.5) + 2 * math.log(1.5) - 1) / 4
        self.assertAlmostEqual(rate_score(train, test, "add")["nats_per_event"], gain, places=6)
        with self.assertRaises(ValueError):
            rate_score(train, test, "cancel")
        train.flow, train.move = [-1, 0, 1], [-200, 0, 200]
        test.flow, test.move = [1, -1, 0], [-200, 200, 0]
        self.assertEqual(price_score(train, test, "same")["error_reduction"], -3)
        train.move = [0, 200, 400]
        score = price_score(train, test, "same")
        self.assertAlmostEqual(score["reduction_vs_training_mean"], 1 - 11 / 5, places=6)


if __name__ == "__main__":
    unittest.main()
