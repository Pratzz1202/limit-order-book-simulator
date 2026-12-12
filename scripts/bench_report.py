import argparse
import os
import platform
import subprocess
import sys
import time

from lobtools import LatencyDigest, find_latency_files, iter_latency_values

def run_engine(args, latency_path):
    cmd = [
        args.engine,
        args.input,
        "--backend", args.backend,
        "--tick-scale", str(args.tick_scale),
        "--order-pool-orders", str(args.order_pool_orders),
        "--async-io",
        "--async-io-capacity", str(args.async_io_capacity),
        "--trades-csv", "-",
        "--quotes-csv", "-",
        "--events-csv", "-",
        "--latency-csv", latency_path,
    ]
    if args.threads > 1:
        cmd += ["--threads", str(args.threads), "--io-mode", "sharded"]
    if args.backend == "ladder":
        if args.ladder_auto:
            cmd += ["--ladder-auto"]
            if args.ladder_pad:
                cmd += ["--ladder-pad", str(args.ladder_pad)]
        else:
            cmd += ["--ladder-min", str(args.ladder_min), "--ladder-max", str(args.ladder_max)]
    if args.queue_policy:
        cmd += ["--queue-policy", args.queue_policy]
    if args.queue_backoff_us is not None:
        cmd += ["--queue-backoff-us", str(args.queue_backoff_us)]
    subprocess.check_call(cmd)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", required=True)
    ap.add_argument("--engine", default="./build/orderbook_simulator")
    ap.add_argument("--out", default="data/bench/bench_report.md")
    ap.add_argument("--latency-out", default="data/bench/bench_latency.csv")
    ap.add_argument("--threads", type=int, default=1)
    ap.add_argument("--backend", default="ladder")
    ap.add_argument("--ladder-auto", action="store_true")
    ap.add_argument("--ladder-min", type=float, default=95.0)
    ap.add_argument("--ladder-max", type=float, default=105.0)
    ap.add_argument("--ladder-pad", type=float, default=0.05)
    ap.add_argument("--tick-scale", type=int, default=100)
    ap.add_argument("--order-pool-orders", type=int, default=400000)
    ap.add_argument("--async-io-capacity", type=int, default=131072)
    ap.add_argument("--queue-policy", default="")
    ap.add_argument("--queue-backoff-us", type=int, default=None)
    ap.add_argument("--no-run", action="store_true")
    args = ap.parse_args()

    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    os.makedirs(os.path.dirname(args.latency_out) or ".", exist_ok=True)

    t0 = time.perf_counter()
    if not args.no_run:
        run_engine(args, args.latency_out)
    t1 = time.perf_counter()

    lat_files = find_latency_files(args.latency_out, args.threads)
    digest = LatencyDigest().update(iter_latency_values(lat_files))
    total = digest.count
    if total == 0:
        print("[bench] no latency samples found", file=sys.stderr)
        sys.exit(1)

    d = digest.summary()
    mean, p50, p95, p99, p999 = d["mean"], d["p50"], d["p95"], d["p99"], d["p999"]
    elapsed = t1 - t0
    throughput = (total / elapsed) if elapsed > 0 else 0.0

    size_bytes = os.path.getsize(args.input) if os.path.exists(args.input) else 0
    cpu = platform.processor() or "unknown"
    cores = os.cpu_count() or 0
    osname = platform.platform()

    report = []
    report.append("# Benchmark Report")
    report.append("")
    report.append(f"- Input file: `{args.input}`")
    report.append(f"- Size: {size_bytes} bytes")
    report.append(f"- Events: {total}")
    report.append(f"- Threads: {args.threads}")
    report.append(f"- Backend: {args.backend}")
    report.append(f"- Tick scale: {args.tick_scale}")
    report.append(f"- Order pool: {args.order_pool_orders} orders")
    report.append(f"- Queue policy: {args.queue_policy or 'block'}")
    if not args.no_run:
        report.append(f"- Wall time: {elapsed:.2f} s")
        report.append(f"- Throughput: {throughput:.2f} ev/s")
    report.append("")
    report.append("## Latency (ns)")
    report.append(f"- Mean: {mean:.2f}")
    report.append(f"- P50: {p50:.2f}")
    report.append(f"- P95: {p95:.2f}")
    report.append(f"- P99: {p99:.2f}")
    report.append(f"- P999: {p999:.2f}")
    report.append("")
    report.append("## System")
    report.append(f"- CPU: {cpu}")
    report.append(f"- Cores: {cores}")
    report.append(f"- OS: {osname}")
    report.append("")
    report.append("## Notes")
    report.append(f"- Latency samples: {total} (overflow samples: {d['overflow']})")
    report.append("- Latency measures `MatchingEngine::processEvent` only; parsing and queueing excluded.")
    report.append("- Throughput is events/wall-second for the whole process, including startup and I/O.")

    content = "\n".join(report) + "\n"
    with open(args.out, "w") as f:
        f.write(content)
    print(content)
    print(f"[bench] report written -> {args.out}")

if __name__ == "__main__":
    main()
