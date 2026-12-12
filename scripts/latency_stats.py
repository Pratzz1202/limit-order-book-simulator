"""Print latency percentiles from latency.csv (or its per-thread shards)."""

import argparse
import sys

from lobtools import LatencyDigest, find_latency_files, iter_latency_values

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--lat", "--latency", dest="lat", default="data/latency.csv")
    ap.add_argument("--max-ns", type=int, default=1_000_000,
                    help="histogram ceiling; samples above are counted in the tail")
    args = ap.parse_args()

    paths = find_latency_files(args.lat)
    if not paths:
        print(f"[lat_stats] latency file not found: {args.lat}", file=sys.stderr)
        sys.exit(1)

    digest = LatencyDigest(args.max_ns).update(iter_latency_values(paths))
    if not digest.count:
        print("[lat_stats] no samples")
        return

    s = digest.summary()
    print(f"[lat_stats] files={len(paths)} samples={s['count']}")
    print(f"[lat_stats] mean={s['mean']:.2f} ns")
    print(f"[lat_stats] p50 ={s['p50']:.2f} ns")
    print(f"[lat_stats] p95 ={s['p95']:.2f} ns")
    print(f"[lat_stats] p99 ={s['p99']:.2f} ns")
    print(f"[lat_stats] p999={s['p999']:.2f} ns")
    print(f"[lat_stats] max ={s['max']:.2f} ns")
    if s["overflow"]:
        print(f"[lat_stats] note: {s['overflow']} sample(s) above --max-ns={args.max_ns}")
    print("[lat_stats] measures MatchingEngine::processEvent only (parsing excluded)")

if __name__ == "__main__":
    main()
