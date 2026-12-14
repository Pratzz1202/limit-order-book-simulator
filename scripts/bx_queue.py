"""Fit a cancellation rule on one BX date and score it unchanged on later dates."""

import argparse
from datetime import datetime
import gzip
import io
import json
from pathlib import Path

from bx_rates import SYMBOLS, read_day
from measure_flow import digest
from queue_study import Tracker, WEIGHTS


def compare(paths):
    chosen, results, seen = {}, {}, set()
    for path in paths:
        day = datetime.strptime(path.name, "%Y%m%d.BX_ITCH_50.gz").date().isoformat()
        sha = digest(path)
        if sha in seen or (results and day <= max(results)):
            raise ValueError("expected distinct files in chronological order")
        seen.add(sha)
        trackers = {symbol: Tracker() for symbol in SYMBOLS}
        with gzip.open(path) as raw, io.BufferedReader(raw, 1024 * 1024) as stream:
            read_day(stream, trackers)
        row = {"sha256": sha}
        for symbol, tracker in trackers.items():
            scores = row[symbol] = tracker.summary()
            if not results:
                if not scores["observations"]:
                    raise ValueError(f"no calibration observations for {symbol}")
                chosen[symbol] = min(WEIGHTS, key=tracker.errors.get)
        results[day] = row
    return dict(training=next(iter(results)), selected=chosen, sessions=results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+")
    args = parser.parse_args()
    if len(args.paths) < 2:
        parser.error("provide training and evaluation dates")
    try:
        print(json.dumps(compare(args.paths), indent=2))
    except (ValueError, OSError, EOFError) as exc:
        parser.exit(1, f"{exc}\n")
