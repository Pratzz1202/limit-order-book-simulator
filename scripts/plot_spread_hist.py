import argparse, os, sys

from lobtools import init_matplotlib_cache

init_matplotlib_cache()
import pandas as pd  # noqa: E402
import matplotlib  # noqa: E402
matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

parser = argparse.ArgumentParser()
parser.add_argument("--quotes", default="data/quotes.csv")
parser.add_argument("--out",    default="data/plots/spread_hist.png")
parser.add_argument("--no-show", action="store_true")
parser.add_argument("--symbol", default="")
args = parser.parse_args()

os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)

if not os.path.exists(args.quotes):
    print(f"[plot_spread] quotes not found: {args.quotes}", file=sys.stderr); sys.exit(1)

q = pd.read_csv(args.quotes)
if args.symbol:
    if "symbol" not in q.columns:
        sys.exit("[plot_spread] missing 'symbol' column in quotes CSV")
    q = q[q["symbol"] == args.symbol]
if "spread" not in q.columns:
    print("[plot_spread] missing 'spread' column in quotes CSV", file=sys.stderr)
    sys.exit(1)
spreads = pd.to_numeric(q["spread"], errors="coerce")
spreads = spreads[spreads.abs() < float("inf")]
if spreads.empty:
    sys.exit("[plot_spread] no finite spreads for the selected quotes")

plt.figure()
plt.hist(spreads, bins=50)
plt.title("Spread histogram")
plt.xlabel("spread")
plt.ylabel("count")
plt.tight_layout()
plt.savefig(args.out, dpi=160)
print(f"[plot_spread] saved -> {args.out}")
if not args.no_show:
    plt.show()
