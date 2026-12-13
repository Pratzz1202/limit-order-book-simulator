import argparse
import csv
import subprocess
import re
import statistics

LINE_RE = re.compile(r"elapsed=([0-9.e+-]+)s ops/s=([0-9.e+-]+) ns/op=([0-9.e+-]+)")

def run_once(engine, backend, args):
    cmd = [engine, "--backend", backend,
           "--events", str(args.events),
           "--warmup", str(args.warmup),
           "--max-active", str(args.max_active),
           "--tick-scale", str(args.tick_scale),
           "--cancel-pct", str(args.cancel_pct), "--modify-pct", str(args.modify_pct),
           "--aggressive-pct", str(args.aggressive_pct)]
    if args.order_pool_mb > 0:
        cmd += ["--order-pool-mb", str(args.order_pool_mb)]
    if args.order_pool_orders and args.order_pool_orders > 0:
        cmd += ["--order-pool-orders", str(args.order_pool_orders)]
    cmd += ["--price-min", str(args.price_min), "--price-max", str(args.price_max)]
    out = subprocess.check_output(cmd, text=True)
    counts = re.search(r"trades=(\d+) fills=(\d+) activeOrders=(\d+)", out)
    counters = re.search(r"instructions=(\d+) cycles=(\d+)", out)
    tails = re.search(r"p99=(\d+) p999=(\d+)", out)
    if not counts or not tails:
        raise RuntimeError("missing workload counts or percentiles")
    for line in out.splitlines():
        m = LINE_RE.search(line)
        if m:
            return {
                "counts": counts.groups(),
                "profile": (*tails.groups(), *(counters.groups() if counters else ("", ""))),
                "elapsed": float(m.group(1)),
                "ops": float(m.group(2)),
                "ns": float(m.group(3)),
            }
    raise RuntimeError("Failed to parse benchmark output")

def summarize(values):
    if not values:
        return 0.0
    if len(values) == 1:
        return values[0]
    return statistics.median(values)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--csv", help="write every measured run to this CSV")
    ap.add_argument("--engine", default="./build/orderbook_bench")
    ap.add_argument("--events", type=int, default=2_000_000)
    ap.add_argument("--warmup", type=int, default=200_000)
    ap.add_argument("--max-active", type=int, default=200_000)
    ap.add_argument("--tick-scale", type=int, default=100)
    ap.add_argument("--price-min", type=float, default=95.0)
    ap.add_argument("--price-max", type=float, default=105.0)
    ap.add_argument("--order-pool-mb", type=float, default=128.0)
    ap.add_argument("--order-pool-orders", type=int, default=0)
    ap.add_argument("--cancel-pct", type=float, default=0.20)
    ap.add_argument("--modify-pct", type=float, default=0.10)
    ap.add_argument("--aggressive-pct", type=float, default=0.20)
    ap.add_argument("--runs", type=int, default=5,
                    help="repetitions per backend; a single run cannot separate "
                         "a real difference from thermal drift")
    args = ap.parse_args()

    backends = ["map", "flat", "ladder"]
    results = {}
    expected_counts = None
    if args.runs < 1:
        ap.error("--runs must be positive")

    # Interleave the three backends to spread thermal drift across runs.
    samples = {b: {"elapsed": [], "ops": [], "ns": [], "profile": []} for b in backends}
    for trial in range(args.runs):
        start = trial % len(backends)
        for b in backends[start:] + backends[:start]:
            r = run_once(args.engine, b, args)
            if expected_counts is None:
                expected_counts = r["counts"]
            elif r["counts"] != expected_counts:
                raise RuntimeError(f"{b}: trade, fill or order counts differ")
            samples[b]["profile"].append(r["profile"])
            samples[b]["elapsed"].append(r["elapsed"])
            samples[b]["ops"].append(r["ops"])
            samples[b]["ns"].append(r["ns"])

    for b in backends:
        results[b] = {
            "elapsed": summarize(samples[b]["elapsed"]),
            "ops": summarize(samples[b]["ops"]),
            "ns": summarize(samples[b]["ns"]),
            "ns_min": min(samples[b]["ns"]),
            "ns_max": max(samples[b]["ns"]),
        }

    if args.csv:
        with open(args.csv, "w", newline="") as f:
            writer = csv.writer(f, lineterminator="\n")
            writer.writerow(["backend", "run", "elapsed_s", "ops_per_s", "ns_per_op", "trades", "fills", "resting",
                             "p99_ns", "p999_ns", "instructions", "cycles"])
            for i in range(args.runs):
                for backend in backends:
                    values = samples[backend]
                    writer.writerow([backend, i + 1, values["elapsed"][i], values["ops"][i],
                                     values["ns"][i], *expected_counts, *values["profile"][i]])

    headers = ["backend", "ops/s", "ns/op", "ns/op range", "elapsed(s)"]
    widths = [9, 14, 12, 20, 12]
    line = "".join(h.ljust(w) for h, w in zip(headers, widths))
    print(line)
    print("-" * len(line))
    for b in backends:
        r = results[b]
        row = [
            b,
            f"{r['ops']:.3e}",
            f"{r['ns']:.2f}",
            f"{r['ns_min']:.1f}-{r['ns_max']:.1f}",
            f"{r['elapsed']:.3f}",
        ]
        print("".join(v.ljust(w) for v, w in zip(row, widths)))
    print()
    print(f"Median of {args.runs} interleaved runs per backend")
    print("trades={} fills={} resting_orders={}".format(*expected_counts))

if __name__ == "__main__":
    main()
