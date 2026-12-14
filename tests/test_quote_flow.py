"""Per-price FIFO audit and synthetic top-of-book paths with known outcomes."""

import random
import sys
import unittest
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from audit_fifo import audit
from convert_itch_to_engine import make_time_converter
from feed_time import clock, parse_ns
from quote_flow import (HALF_HOUR, SPLIT, START, Quote, Step, calibrate, distance, distribution,
                        draw, fit, generate, previous_odds, verify)


def event(t, kind, oid, size, price=100):
    return [str(t), kind, oid, size, price, 1]


def row(qty, price=100):
    return [110, 40, price, qty]


class ClockTest(unittest.TestCase):
    def test_exact_clock_across_formats(self):
        for unit, value in (("hms", "09:30:00.000000001"), ("seconds", "34200.000000001"),
                            ("millis", "34200000.000001"), ("micros", "34200000000.001"),
                            ("nanos", "34200000000001")):
            self.assertEqual(make_time_converter(unit)(value), "09:30:00.000000001")
        self.assertEqual(clock(parse_ns("34200")), "09:30:00")
        for invalid in ("-1", "0.", "86400", "0.1234567890", "NaN"):
            with self.assertRaises(ValueError):
                parse_ns(invalid)
        with self.assertRaises(ValueError):
            make_time_converter("nanos")("0.1")


class AuditTest(unittest.TestCase):
    def test_older_volume_at_end_of_tied_fills(self):
        events = [event(1, 1, 5, 50, 99), event(2, 1, 6, 5), event(3, 1, 7, 3),
                  event(4, 4, 7, 3), event("4.0", 4, 6, 2), event(5, 4, 6, 2)]
        books = [row(50, 99), row(5), row(8), row(5), row(3), row(1)]
        report = audit(events, books)
        self.assertEqual(report["outcomes"], {"older_known": 1, "oldest_known": 2})
        item, = report["conflicts"]
        self.assertEqual((item["row"], item["first_added"], item["added"]), (4, 2, 3))
        self.assertEqual((item["older_shares"], item["older_left_at_timestamp_end"]), (5, 3))

    def test_returning_level_loses_history(self):
        events = [event(1, 1, 1, 1), event(2, 1, 2, 5), event(3, 1, 3, 9, 101),
                  event(4, 3, 3, 9, 101), event(5, 4, 2, 1)]
        books = [row(1), row(6), row(9, 101), row(5), row(4)]
        self.assertEqual(audit(events, books)["outcomes"], {"unseen_add": 1})

    def test_id_checks_beyond_aggregate_depth(self):
        initial = [event(1, 1, 1, 10), event(2, 1, 2, 3)]
        for invalid in [event(3, 1, 2, 4), event(3, 4, 2, 4), event(3, 3, 2, 1),
                        event(3, 2, 2, 3), event(3, 4, 2, 2, 99)]:
            with self.assertRaises(ValueError):
                audit(initial + [invalid], [row(10), row(13), row(9)])


class PathTest(unittest.TestCase):
    def test_lagged_odds_exclude_current_and_future_blocks(self):
        q = Quote(SPLIT, (102, 100), (20, 30))
        sample = [q._replace(time=SPLIT-HALF_HOUR-1, trade=True),
                  q._replace(time=SPLIT-HALF_HOUR, trade=True),
                  q._replace(time=SPLIT-1), q._replace(time=SPLIT-1), q]
        self.assertEqual(previous_odds(sample, SPLIT), 0.5)
        self.assertEqual(previous_odds(sample + [q._replace(trade=True)], SPLIT), 0.5)
        with self.assertRaises(ValueError):
            previous_odds([q], SPLIT)

    def test_odds_only_weight_legal_moves(self):
        q = Quote(START, (102, 100), (20, 30))
        trade = Step(1, 0, 2, 10, False, True)
        cancel = trade._replace(trade=False)
        invalid = trade._replace(size=20)
        rng = random.Random(7)
        pool = [trade, cancel, invalid]
        moves = Counter(draw(rng, pool, q, 3) for _ in range(10000))
        self.assertEqual(moves[invalid], 0)
        self.assertAlmostEqual(moves[trade] / 10000, 0.75, delta=0.025)
        self.assertIsNone(draw(rng, [invalid], q, 3))

    def test_half_hour_evaluation(self):
        def pair(t):
            return [Quote(t, (103, 100), (2, 5)), Quote(t+HALF_HOUR//5, (103, 100), (1, 5), True)]

        start = SPLIT - HALF_HOUR
        train = [Quote(start-HALF_HOUR//5, (103, 100), (1, 5))] + pair(start)
        test = [q for i in range(6) for q in pair(SPLIT + i * HALF_HOUR)]
        with TemporaryDirectory() as tmp, patch("quote_flow.SEEDS", (7,)):
            work = Path(tmp)
            (work / "data").mkdir()
            result = calibrate(train, test, fit(train), ENGINE, work)
        self.assertEqual(len(result["blocks"]), 6)
        self.assertEqual(result["blocks"][-1]["end"], "15:59:50")
        self.assertEqual(result["mae_percentage_points"], dict(previous=0, frozen=0, rolling=0))

    def test_block_cutoff_and_exposure(self):
        q = Quote(SPLIT, (103, 100), (1, 5))
        pool = fit([q, q._replace(time=SPLIT+2, sizes=(2, 5)), q._replace(time=SPLIT+4)])
        path, _ = generate(pool, q, 10, 7, True, stop=SPLIT+6)
        self.assertEqual([item.time - SPLIT for item in path], [0, 2, 4])
        spread, depth, waits = distribution(path, SPLIT+6)
        self.assertEqual((sum(spread.values()), sum(depth.values()), waits), (6, 12, {2: 1}))

    def test_distributions(self):
        a = Quote(START, (104, 100), (20, 10))
        b = Quote(START + 3, (103, 100), (5, 10))
        path = [a, b, b._replace(sizes=(7, 10)), a._replace(time=START+4)]
        spread, depth, waits = distribution(path)
        self.assertEqual(spread, {4: 3, 3: 1})
        self.assertEqual(depth, Counter({20: 3, 10: 4, 7: 1}))
        self.assertEqual(waits, {0: 1, 1: 1, 3: 1})
        self.assertEqual(distance(spread, Counter({3: 10})), 0.75)
        self.assertEqual(distance(depth, depth), 0)
        with self.assertRaises(ValueError):
            distance(Counter(), depth)

    def test_sampling_direction_and_fallback(self):
        a = Quote(START, (105, 100), (3, 4))
        b = a._replace(time=START+1, sizes=(3, 5))
        c = a._replace(time=START+3)
        model = fit([a, b, c])
        path, misses = generate(model, a, 2, 7, True)
        self.assertEqual(path, [a, b, c])
        self.assertEqual(misses, 0)
        path, misses = generate(model, a._replace(sizes=(500, 4)), 1, 7, True)
        self.assertEqual((path[1].sizes, misses), ((500, 5), 1))
        with self.assertRaises(ValueError):
            generate(fit([a, b]), b, 1, 7, True)

    def test_replay_ties_improvements_depletions_and_resizes(self):
        path = [
            Quote(START, (103, 100), (10, 5)),
            Quote(START+1, (103, 101), (10, 4)),
            Quote(START+1, (103, 101), (6, 4), True),
            Quote(START+2, (103, 99), (6, 20), True),
            Quote(START+4, (104, 99), (1, 20)),
            Quote(START+8, (104, 99), (7, 20)),
            Quote(START+9, (104, 99), (7, 12)),
            Quote(START+9, (105, 99), (10, 12), True),
        ]
        with TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "data").mkdir()
            feed = verify(ENGINE, work, path)
            self.assertIn("09:30:10.000000001 MARKET BUY 4", feed.read_text())


if __name__ == "__main__":
    ENGINE = Path(sys.argv.pop(1)).resolve()
    unittest.main()
