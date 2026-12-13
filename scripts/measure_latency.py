"""Compile the same microbenchmark against the baseline and this checkout."""

import csv
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASE = "12cfdd7"
FILES = ("include/domain/order.h", "include/domain/orderbook.h", "include/domain/book_events.h",
         "include/domain/price_format.h", "src/domain/order.cpp", "src/domain/orderbook.cpp")


def build(folder, source):
    binary = folder / source.name
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-O3", "-DNDEBUG",
                    "-I", source / "include", ROOT / "bench/latency.cpp",
                    source / FILES[-2], source / FILES[-1], "-o", binary], check=True)
    return binary


def compare(folder):
    baseline = folder / "old" / "baseline"
    for name in FILES:
        path = baseline / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_bytes(subprocess.check_output(["git", "show", f"{BASE}:{name}"], cwd=ROOT))
    builds = [("baseline", build(folder, baseline)), ("current", build(folder, ROOT))]
    writer = csv.writer(sys.stdout, lineterminator="\n")
    for trial in range(1, 8):
        for name, exe in builds:
            output = subprocess.check_output([exe], text=True).splitlines()
            header, *rows = csv.reader(output)
            if trial == 1 and name == "baseline":
                writer.writerow(["trial", "version", *header])
            for row in rows:
                writer.writerow([trial, name, *row])
        builds.reverse()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        compare(Path(temp))
