"""Run matched local builds in alternating order. Only the standard library is required."""

import argparse
import csv
import os
import re
from pathlib import Path
from statistics import median
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
BASE = "05e1fd0a42dd2024aea9dfcc1c08a5dac7cbf079"
BACKENDS = ("map", "flat", "ladder")


def compile_driver(temp, version, compiler):
    headers = temp / version / "domain"
    headers.mkdir(parents=True)
    sources = ["src/domain/orderbook.cpp", "src/domain/order.cpp"]
    names = ("book_events", "order", "orderbook", "price_format")
    required = sources + [f"include/domain/{name}.h" for name in names]
    for path in required:
        if version == "baseline":
            contents = subprocess.check_output(["git", "show", f"{BASE}:{path}"], cwd=ROOT)
        else:
            contents = (ROOT / path).read_bytes()
        (headers / Path(path).name).write_bytes(contents)
    binary = temp / version / "run"
    subprocess.run(
        [compiler, "-std=c++20", "-O3", "-DNDEBUG", "-I", headers.parent,
         ROOT / "bench/scaling.cpp", *(headers / Path(s).name for s in sources), "-o", binary],
        check=True,
    )
    return binary


def summarize(records):
    groups = {}
    for case, backend, size, stride, span, version, trial, count, ns in records:
        key = case, backend, size, stride, span, version
        groups.setdefault(key, []).append(ns / count)
    print("case,backend,size,stride,span,version,median_ns,min_ns,max_ns")
    for key, samples in sorted(groups.items()):
        print(*key, round(median(samples), 2), round(min(samples), 2), round(max(samples), 2), sep=",")


def mixed(binaries, trials, output):
    """Use the normal mixed-workload benchmark as a control for the narrow probes."""
    common = ["--events", "1000000", "--warmup", "200000", "--price-min", "95",
              "--price-max", "105", "--seed", "42", "--order-pool-mb", "128"]
    deep = ["--cancel-pct", "0.02", "--modify-pct", "0.03", "--aggressive-pct", "0.02"]
    results = []
    for workload, options in (("shallow", []), ("deep", deep)):
        expected = None
        for t in range(trials):
            versions = list(zip(("baseline", "current"), binaries))
            if t % 2:
                versions.reverse()
            for backend in BACKENDS:
                for label, exe in versions:
                    raw = subprocess.check_output([exe, "--backend", backend, *common, *options],
                                                  text=True)
                    counts = re.search(r"trades=(\d+) fills=(\d+) activeOrders=(\d+)", raw)
                    ns = re.search(r"ns/op=([0-9.eE+-]+)", raw)
                    if not counts or not ns:
                        raise ValueError("unrecognized benchmark output")
                    if expected is None:
                        expected = counts.groups()
                    if expected != counts.groups():
                        raise ValueError(f"workload mismatch in {workload} {backend} {label}")
                    results.append([workload, backend, label, t + 1, float(ns[1]), *expected])
    with output.open("w", newline="") as file:
        writer = csv.writer(file, lineterminator="\n")
        writer.writerow(["workload", "backend", "version", "trial", "ns_per_op",
                         "trades", "fills", "resting"])
        writer.writerows(results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("scaling.csv"))
    parser.add_argument("--compiler", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--trials", type=int, default=8)
    parser.add_argument("--mixed", nargs=2, metavar=("OLD_BENCH", "NEW_BENCH"),
                        help="compare two orderbook_bench executables on mixed traffic")
    args = parser.parse_args()
    if args.trials < 1:
        parser.error("trials must be positive")
    if args.mixed:
        mixed(args.mixed, args.trials, args.out)
        return
    results = []
    with TemporaryDirectory() as work:
        binaries = {v: compile_driver(Path(work), v, args.compiler) for v in ("baseline", "current")}
        for trial in range(args.trials):
            versions = list(binaries)
            if trial % 2:
                versions.reverse()
            order = BACKENDS[trial % 3:] + BACKENDS[:trial % 3]
            for backend in order:
                for version in versions:
                    rows = subprocess.check_output([binaries[version], backend], text=True)
                    for row in csv.reader(rows.splitlines()):
                        case, size, stride, span, count, ns = row
                        results.append((case, backend, int(size), int(stride), int(span), version,
                                        trial + 1, int(count), int(ns)))
    with args.out.open("w", newline="") as file:
        writer = csv.writer(file, lineterminator="\n")
        writer.writerow(("case", "backend", "size", "stride", "span", "version", "trial",
                         "operations", "total_ns"))
        writer.writerows(results)
    summarize(results)


if __name__ == "__main__":
    main()
