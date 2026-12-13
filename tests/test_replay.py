"""Compare complete replays across storage backends and thread counts."""

import csv
import filecmp
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from check_generated import check_generated


def run(engine, generator, work, events=50000):
    if not 1 <= events <= 2**31 - 2:
        raise ValueError("event count outside the ID range")
    timeout = max(60, events // 5000)
    for option, value in [("--active-window", "0"), ("--n", "-1"), ("--base-price", "nan"),
                          ("--market-prob", "1.5"), ("--price-range", "2147483647")]:
        result = subprocess.run([generator, "--n", "1", "--out", work / "invalid.txt",
                                 option, value], capture_output=True, timeout=5)
        if result.returncode != 2:
            raise AssertionError(f"expected an argument error for {option} {value}")
    feed = work / "feed.txt"
    subprocess.run([generator, "--n", str(events), "--out", feed, "--symbols", "AAPL,MSFT,GOOG",
                    "--seed", "42"], check=True, timeout=timeout)
    with feed.open("a") as stream:
        stream.write(f"bad input\n15:59:59 LIMIT BUY 1 10 id={events + 1} tif=FOK symbol=AAPL\n")
    outputs = ["trades", "quotes", "events", "latency"]
    reference = {}
    for mode in ["map", "flat", "ladder", "sharded"]:
        dest = work / mode
        dest.mkdir()
        args = [engine, feed, "--quotes-depth", "3", "--run-meta", dest / "meta.json",
                "--check-invariants-every", "5000"]
        if mode == "sharded":
            args.extend(["--threads", "4", "--queue-capacity", "8", "--async-io",
                         "--async-io-capacity", "16"])
        else:
            args.extend(["--backend", mode])
        if mode == "ladder":
            args.append("--ladder-auto")
        for output in outputs:
            args.extend([f"--{output}-csv", dest / f"{output}.csv"])
        subprocess.run(args, check=True, timeout=timeout)
        meta = json.loads((dest / "meta.json").read_text())
        if meta["parse_rejects"] != 1 or meta["queue_dropped"] != 0:
            raise AssertionError(f"{mode}: unexpected rejects or drops")
        if not reference:
            reference = meta["stats"]
        if reference != meta["stats"]:
            raise AssertionError(f"{mode}: inconsistent run counters")

        for output in outputs:
            path = dest / f"{output}.csv"
            if mode == "sharded":
                merge = Path(__file__).resolve().parents[1] / "scripts" / "merge_shards.py"
                subprocess.run([sys.executable, merge, "--input", path, "--out", path], check=True)
            with path.open(newline="") as stream:
                rows = csv.reader(stream)
                width = len(next(rows))
                count = 0
                for count, row in enumerate(rows, 1):
                    if len(row) != width:
                        raise AssertionError(f"{path}:{count + 1} has {len(row)} columns, expected {width}")
            if not count or (output == "latency" and count != events + 1):
                raise AssertionError(f"{path}: unexpected row count {count}")
            if output == "latency":
                continue
            if not filecmp.cmp(path, work / "map" / path.name, shallow=False):
                raise AssertionError(f"{mode}: {path.name} differs from the single-threaded map")
            print(mode, output, count)
        if mode == "map":
            print("edits after fills", dict(check_generated(dest)))


if __name__ == "__main__":
    with TemporaryDirectory() as directory:
        run(sys.argv[1], sys.argv[2], Path(directory), *map(int, sys.argv[3:]))
