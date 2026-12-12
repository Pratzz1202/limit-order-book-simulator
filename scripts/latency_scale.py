import argparse
import os
import subprocess
import sys
import time

from lobtools import LatencyDigest, find_latency_files, iter_latency_values, ensure_dir

from lobtools import init_matplotlib_cache

init_matplotlib_cache()
import matplotlib  # noqa: E402
matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

def generate_data(gen, n, out_path, symbols, tick_scale):
    cmd = [
        gen,
        "--n", str(n),
        "--out", out_path,
        "--symbols", symbols,
        "--tick-scale", str(tick_scale),
    ]
    subprocess.check_call(cmd)

def run_engine(engine, input_path, latency_path, args):
    cmd = [
        engine,
        input_path,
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
    if args.progress_every and args.progress_every > 0:
        cmd += ["--progress-every", str(args.progress_every)]
    subprocess.check_call(cmd)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", default="./build/orderbook_simulator")
    ap.add_argument("--gen", default="./build/orderbook_gen")
    ap.add_argument("--out-dir", default="data/bench")
    ap.add_argument("--plot", default="data/plots/latency_vs_size.png")
    ap.add_argument("--out-csv", default="data/bench/latency_vs_size.csv")
    ap.add_argument("--no-plot", action="store_true")
    ap.add_argument("--sizes", default="100000,500000,1000000,5000000,10000000")
    ap.add_argument("--symbols", default="AAPL,MSFT,GOOG")
    ap.add_argument("--tick-scale", type=int, default=100)
    ap.add_argument("--threads", type=int, default=1)
    ap.add_argument("--backend", default="ladder")
    ap.add_argument("--ladder-auto", action="store_true")
    ap.add_argument("--ladder-min", type=float, default=95.0)
    ap.add_argument("--ladder-max", type=float, default=105.0)
    ap.add_argument("--ladder-pad", type=float, default=0.05)
    ap.add_argument("--order-pool-orders", type=int, default=400000)
    ap.add_argument("--async-io-capacity", type=int, default=131072)
    ap.add_argument("--queue-policy", default="")
    ap.add_argument("--queue-backoff-us", type=int, default=None)
    ap.add_argument("--progress-every", type=int, default=0)
    ap.add_argument("--no-generate", action="store_true")
    args = ap.parse_args()

    sizes = [int(s.strip()) for s in args.sizes.split(",") if s.strip()]
    if not sizes:
        print("[bench] no sizes provided", file=sys.stderr)
        sys.exit(1)

    ensure_dir(args.out_dir)
    if not args.no_plot:
        ensure_dir(os.path.dirname(args.plot))
    ensure_dir(os.path.dirname(args.out_csv))

    rows = []
    for n in sizes:
        input_path = os.path.join(args.out_dir, f"synth_{n}.txt")
        latency_path = os.path.join(args.out_dir, f"latency_{n}.csv")

        if not args.no_generate:
            generate_data(args.gen, n, input_path, args.symbols, args.tick_scale)
        elif not os.path.exists(input_path):
            print(f"[bench] missing input file: {input_path}", file=sys.stderr)
            sys.exit(1)

        t0 = time.perf_counter()
        run_engine(args.engine, input_path, latency_path, args)
        t1 = time.perf_counter()

        latency_files = find_latency_files(latency_path, args.threads)
        if not latency_files:
            print(f"[bench] no latency file(s) for {latency_path}", file=sys.stderr)
            continue
        # Streaming histogram: holding every sample in a list made the 5M and
        # 10M sizes unrunnable, which is why they never reached the output CSV.
        digest = LatencyDigest().update(iter_latency_values(latency_files))
        if not digest.count:
            print(f"[bench] empty latency file(s): {latency_files}", file=sys.stderr)
            continue

        d = digest.summary()
        mean, p50, p95, p99, p999 = d["mean"], d["p50"], d["p95"], d["p99"], d["p999"]
        rows.append((n, mean, p50, p95, p99, p999, t1 - t0))
        print(f"[bench] n={n} mean={mean:.2f} p50={p50:.2f} p95={p95:.2f} p99={p99:.2f} p999={p999:.2f} wall={t1 - t0:.2f}s")

    if not rows:
        print("[bench] no results to plot", file=sys.stderr)
        sys.exit(1)

    rows.sort(key=lambda r: r[0])
    with open(args.out_csv, "w") as f:
        f.write("events,mean,p50,p95,p99,p999,wall_s\n")
        for r in rows:
            f.write(f"{r[0]},{r[1]:.4f},{r[2]:.4f},{r[3]:.4f},{r[4]:.4f},{r[5]:.4f},{r[6]:.4f}\n")
    print(f"[bench] saved csv -> {args.out_csv}")

    if not args.no_plot:
        xs = [r[0] for r in rows]
        mean = [r[1] for r in rows]
        p50 = [r[2] for r in rows]
        p95 = [r[3] for r in rows]
        p99 = [r[4] for r in rows]
        p999 = [r[5] for r in rows]

        plt.figure(figsize=(8, 5))
        plt.plot(xs, mean, label="mean")
        plt.plot(xs, p50, label="p50")
        plt.plot(xs, p95, label="p95")
        plt.plot(xs, p99, label="p99")
        plt.plot(xs, p999, label="p999")
        plt.xlabel("Events (N)")
        plt.ylabel("Latency (ns)")
        plt.xscale("log")
        plt.yscale("log")
        plt.title("Latency vs Event Count")
        plt.legend()
        plt.tight_layout()
        plt.savefig(args.plot, dpi=160)
        print(f"[bench] saved plot -> {args.plot}")

if __name__ == "__main__":
    main()
