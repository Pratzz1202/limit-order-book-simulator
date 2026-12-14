"""Binary fixtures for BX order references, exposure and frozen rates."""

import io
import math
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from bx_rates import END, START, Book, read_day, score


def message(kind, now, payload, locate=1):
    return kind + struct.pack(">HH", locate, 0) + now.to_bytes(6, "big") + payload


def add(oid, qty, price, t=START):
    return message(b"A", t, struct.pack(">QcI8sI", oid, b"B", qty, b"AAPL    ", price))


def session(orders):
    def system(code, time):
        return message(b"S", time, code, 0)

    records = [system(b"O", 0), message(b"R", 1, b"AAPL    " + bytes(20)),
               message(b"R", 2, b"GOOG    " + bytes(20), 2),
               system(b"S", 3), system(b"Q", START), *orders,
               system(b"M", END), system(b"E", END+1), system(b"C", END+2)]
    return b"".join(struct.pack(">H", len(r)) + r for r in records)


class BXTest(unittest.TestCase):
    def test_replace_removes_before_rejoining(self):
        from queue_study import Tracker

        trackers = {name: Tracker() for name in ("AAPL", "GOOG")}
        stream = session([add(1, 10, 100), add(2, 4, 100),
                          message(b"U", START+1, struct.pack(">QQII", 1, 3, 2, 100)),
                          message(b"E", START+2, struct.pack(">QIQ", 2, 4, 8)),
                          message(b"D", START+3, struct.pack(">Q", 3))])
        read_day(io.BytesIO(stream), trackers)
        report = trackers["AAPL"].summary()
        self.assertEqual(report["orders"], dict(tracked=2, fill=1, cancel=1, open_at_end=0))
        self.assertEqual(report["observations"], 1)
        self.assertEqual(report["mae_shares"]["linear"], 0)

    def test_best_before_each_update(self):
        orders = [
            add(1, 90, 100), add(2, 20, 100), add(3, 50, 99),
            message(b"E", START+2, struct.pack(">QIQ", 1, 10, 8)),
            message(b"C", START+2, struct.pack(">QIQcI", 2, 20, 9, b"N", 101)),
            message(b"E", START+3, struct.pack(">QIQ", 3, 1, 10)),
            message(b"U", START+5, struct.pack(">QQII", 1, 4, 500, 98)),
            message(b"D", START+6, struct.pack(">Q", 3)),
            message(b"X", START+9, struct.pack(">QI", 4, 400)),
            message(b"E", END, struct.pack(">QIQ", 4, 5, 11)),
        ]
        books = read_day(io.BytesIO(session(orders)))
        a = books["AAPL"]
        self.assertEqual(a.orders, {4: (b"B", 95, 98)})
        self.assertEqual(a.executions, [1, 1, 0])
        self.assertEqual(a.away, 1)
        self.assertEqual(a.exposure, [END - START - 5, 2, 3])
        self.assertEqual(a.empty_ns, END - START)
        self.assertEqual(books["GOOG"].empty_ns, 2 * (END - START))

    def test_rejects_incomplete_files_and_bad_updates(self):
        data = session([add(1, 10, 99)])
        for invalid in [data[:-1], data[:-14], data + b"x", data + data,
                        session([add(1, 3, 99), add(1, 3, 99)]),
                        session([add(1, 3, 99), message(b"X", START, struct.pack(">QI", 1, 4))]),
                        session([message(b"D", START, struct.pack(">Q", 3))]),
                        session([add(1, 3, 99), add(2, 3, 99, START-1)])]:
            with self.assertRaises(ValueError):
                read_day(io.BytesIO(invalid))

    def test_unobserved_band_stays_unscored(self):
        train, test = Book(), Book()
        train.exposure, test.exposure = [50, 25, 25], [10, 50, 40]
        train.executions, test.executions = [5, 10, 0], [1, 10, 8]
        self.assertIsNone(score(train, test))
        merged = score(train, test, merge_large=True)
        self.assertEqual((merged["expected"], merged["flat_expected"]), (19, 15))
        self.assertGreater(merged["nats_per_event"], 0)
        self.assertAlmostEqual(merged["count_gain"], math.log(19 / 15) - 4 / 19, places=6)
        self.assertAlmostEqual(merged["allocation_gain"],
                               (math.log(10/19) + 18 * math.log(20/19)) / 19, places=6)


if __name__ == "__main__":
    unittest.main()
