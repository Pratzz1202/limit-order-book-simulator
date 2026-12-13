"""Check what can and cannot be inferred from a truncated post-event book."""

import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


def row(asks, bids):
    return ",".join(f"{a},{x},{b},{y}" for (a, x), (b, y) in zip(asks, bids))


def check(binary, folder):
    messages, books = folder / "messages.csv", folder / "book.csv"

    def run(events, snapshots, *backend, error=None):
        messages.write_text("\r\n".join(events) + "\r\n")
        books.write_text("\n".join(snapshots))  # No terminal newline.
        result = subprocess.run([binary, messages, books, *backend], capture_output=True,
                                text=True, timeout=10)
        if error is not None:
            if result.returncode != 1 or error not in result.stderr or result.stdout:
                raise AssertionError((error, result))
        elif result.returncode or result.stdout.strip() != summary:
            raise AssertionError(result)

    events = [
        "34200,4,14,3,9900,1",           # The maker predates our window.
        "34200.000000001,2,15,2,10100,-1",
        "34200.000000001,1,16,7,9950,1",  # 9000 drops out.
        "34201,4,16,7,9950,1",            # 9000 may have vanished meanwhile.
        "34201.5,2,17,1,8900,1",
        "34202,5,0,30,10000,-1",
        "34203,1,18,6,10100,-1",
        "34204,3,19,10,11000,-1",
    ]
    asks = [(p, 10) for p in range(10100, 11100, 100)]
    bids = [(p, 10) for p in range(9900, 8900, -100)]
    reduced = [(10100, 8)] + asks[1:]
    new_bids = bids[:-1] + [(8900, 4)]
    after_fill = bids[:-1] + [(8900, 3)]
    grown = [(10100, 14)] + asks[1:]
    snapshots = [
        row(asks, bids), row(reduced, bids),
        row(reduced, [(9950, 7)] + bids[:-1]), row(reduced, new_bids),
        row(reduced, after_fill), row(reduced, after_fill),
        row(grown, after_fill), row(grown[:-1] + [(11200, 5)], after_fill),
    ]
    summary = ("rows=8 transitions=7 checked_levels=138 imported_tails=2 equal_times=1 "
               "type1=2 type2=2 type3=1 type4=2 type5=1")
    for backend in [("map",), ("flat",), ("ladder", "8800", "11200")]:
        run(events, snapshots, *backend)

    for i, old, new, error in [
        (1, "10100,8", "10100,9", "row 2: ask level 1"),
        (2, "9950", "9951", "row 3: bid level 1"),
        (3, "8900,4", "8900,5", "row 5: bid level 10"),  # Imported, then checked.
        (3, "9100,10", "9100,8", "row 4: bid level 9"),
        (5, "9900,10", "9900,9", "row 6: bid level 1"),
        (7, "11200", "10901", "row 8: exposed level"),
        (0, "10200", "10100", "unsorted"),
        (0, "9900", "10100", "crossed"),
    ]:
        corrupt = snapshots.copy()
        corrupt[i] = corrupt[i].replace(old, new)
        run(events, corrupt, error=error)

    # Relabel the tail cancellation as a fill. Every displayed size still matches.
    wrong_fill = events.copy()
    wrong_fill[4] = "34201.5,4,17,1,8900,1"
    run(wrong_fill, snapshots, error="row 5: visible execution away from best price")

    for replacement, error in [
        ("34200,2,15,11,10100,-1", "reduction exceeds level"),
        ("34200,2,15,10,10100,-1", "partial cancellation"),
        ("34200,2,15,2,10100,1", "reduction outside known window"),
        ("34200,1,15,2,13000,-1", "add outside visible depth"),
        ("34200,1,15,2,9800,-1", "unexpected crossing"),
        ("34200,7,0,0,0,0", "expected an event of type"),
        ("34199,2,15,2,10100,-1", "time went backwards"),
        ("34200.0000000001,2,15,2,10100,-1", "invalid fractional time"),
        ("34200,2,15,2,10100", "wrong column count"),
    ]:
        run(events[:1] + [replacement] + events[2:], snapshots, error="row 2: " + error)
    run(events, snapshots[:-1], error="missing reference")
    run(events[:-1], snapshots, error="extra rows")
    run(events[:1], snapshots[:1], error="incomplete")
    run(events, [snapshots[0] + ",1"] + snapshots[1:], error="column count")
    run(events, snapshots, "ladder", "9000", "11200", error="row 4: cannot insert")


if __name__ == "__main__":
    with TemporaryDirectory() as temp:
        check(sys.argv[1], Path(temp))
