"""Histogram of per-event engine latency."""

import argparse
import os
import sys

from lobtools import find_latency_files, init_matplotlib_cache, iter_latency_values

init_matplotlib_cache()
import matplotlib  # noqa: E402
matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--lat", "--latency", dest="lat", default="data/latency.csv")
parser.add_argument("--out", default="data/plots/latency_hist.png")
parser.add_argument("--bins", type=int, default=60)
parser.add_argument("--clip-percentile", type=float, default=99.9,
                    help="clip the x axis here so one outlier cannot flatten the plot")
parser.add_argument("--no-show", action="store_true")
args = parser.parse_args()

outdir = os.path.dirname(args.out)
if outdir:
    os.makedirs(outdir, exist_ok=True)

paths = find_latency_files(args.lat)
if not paths:
    print(f"[lat_hist] latency file not found: {args.lat}", file=sys.stderr)
    sys.exit(1)

vals = sorted(iter_latency_values(paths))
if not vals:
    print("[lat_hist] no samples", file=sys.stderr)
    sys.exit(1)

# A single multi-millisecond outlier (a page fault, a scheduler preemption)
# otherwise compresses the entire distribution into the first bin.
cut = vals[min(len(vals) - 1, int(len(vals) * args.clip_percentile / 100.0))]
shown = [v for v in vals if v <= cut]

plt.figure()
plt.hist(shown, bins=args.bins)
plt.title(f"Per-event engine latency (n={len(vals)}, clipped at p{args.clip_percentile:g})")
plt.xlabel("ns (processEvent only; parsing excluded)")
plt.ylabel("count")
plt.tight_layout()
plt.savefig(args.out, dpi=160)
print(f"[lat_hist] saved -> {args.out}  ({len(vals) - len(shown)} sample(s) above the clip)")
if not args.no_show:
    plt.show()
