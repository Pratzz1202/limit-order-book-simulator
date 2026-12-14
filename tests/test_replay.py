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
    subprocess.run([generator, "--n", str(events), "--out", feed,
                    "--symbols", "AAPL,MSFT,GOOG,NVDA,AMZN,META,TSLA,ORCL", "--seed", "42"],
                   check=True, timeout=timeout)
    with feed.open("a") as stream:
        stream.write(f"bad input\n15:59:59 LIMIT BUY 1 10 id={events + 1} tif=FOK symbol=AAPL\n")
    outputs = ["trades", "quotes", "events", "latency"]
    reference = {}
    for mode in ["map", "flat", "ladder", "sharded", "sharded_single_io"]:
        dest = work / mode
        dest.mkdir()
        args = [engine, feed, "--quotes-depth", "3", "--run-meta", dest / "meta.json",
                "--check-invariants-every", "5000"]
        if mode == "sharded":
            args.extend(["--threads", "4", "--queue-capacity", "8", "--async-io",
                         "--async-io-capacity", "16"])
        elif mode == "sharded_single_io":
            args.extend(["--threads", "4", "--io-mode", "single", "--queue-capacity", "4",
                         "--async-io", "--async-io-capacity", "2",
                         "--queue-policy", "throttle", "--queue-backoff-us", "1"])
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
        if mode.startswith("sharded") and meta["shards_with_events"] < 2:
            raise AssertionError(f"{mode}: expected multi-shard activity, got {meta['shards_with_events']}")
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
                header = next(rows)
                width = len(header)
                if output == "latency" and header != ["seq", "ns"]:
                    raise AssertionError(f"{path}: bad latency header {header}")
                count = 0
                data_rows = []
                for count, row in enumerate(rows, 1):
                    if len(row) != width:
                        raise AssertionError(f"{path}:{count + 1} has {len(row)} columns, expected {width}")
                    if output == "latency":
                        seq_v, ns_v = int(row[0]), int(row[1])
                        if seq_v <= 0 or ns_v < 0:
                            raise AssertionError(f"{path}:{count + 1} invalid latency sample {row}")
                    else:
                        data_rows.append(row)
            count = count if output == "latency" else len(data_rows)
            if not count or (output == "latency" and count != events + 1):
                raise AssertionError(f"{path}: unexpected row count {count}")
            if output == "latency":
                continue
            if mode == "sharded_single_io":
                # Single-writer mode interleaves shards in worker completion order;
                # sorting stably by input seq restores canonical order while
                # preserving intra-symbol event order.
                data_rows.sort(key=lambda r: int(r[0]))
                with (work / "map" / path.name).open(newline="") as ref_stream:
                    ref_reader = csv.reader(ref_stream)
                    ref_header = next(ref_reader)
                    if header != ref_header or data_rows != list(ref_reader):
                        raise AssertionError(f"{mode}: {path.name} differs from the single-threaded map")
            elif not filecmp.cmp(path, work / "map" / path.name, shallow=False):
                raise AssertionError(f"{mode}: {path.name} differs from the single-threaded map")
            print(mode, output, count)
        if mode == "map":
            print("edits after fills", dict(check_generated(dest)))


if __name__ == "__main__":
    with TemporaryDirectory() as directory:
        run(sys.argv[1], sys.argv[2], Path(directory), *map(int, sys.argv[3:]))
