import argparse, os, sys

from lobtools import init_matplotlib_cache

init_matplotlib_cache()
import pandas as pd  # noqa: E402
import matplotlib  # noqa: E402
matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

parser = argparse.ArgumentParser()
parser.add_argument("--quotes", default="data/quotes.csv")
parser.add_argument("--trades", default="data/trades.csv")
parser.add_argument("--out",    default="data/plots/price_over_time.png")
parser.add_argument("--no-show", action="store_true")
parser.add_argument("--symbol", default="")
args = parser.parse_args()

os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)

if not os.path.exists(args.quotes):
    print(f"[plot_price] quotes not found: {args.quotes}", file=sys.stderr); sys.exit(1)
if not os.path.exists(args.trades):
    print(f"[plot_price] trades not found: {args.trades}", file=sys.stderr); sys.exit(1)

q = pd.read_csv(args.quotes)
t = pd.read_csv(args.trades)

if args.symbol and "symbol" in q.columns:
    q = q[q["symbol"] == args.symbol]
if args.symbol and "symbol" in t.columns:
    t = t[t["symbol"] == args.symbol]

mids = int(q["mid"].notna().sum()) if "mid" in q.columns else 0
print(f"[plot_price] quotes={len(q)} rows, trades={len(t)} rows, non-NaN mids={mids}")

q["i"] = q["seq"] if "seq" in q.columns else range(len(q))
t["i"] = t["seq"] if "seq" in t.columns else range(len(t))

plt.figure()
if "best_bid" in q.columns and len(q):
    plt.plot(q["i"], q["best_bid"], label="best_bid", linewidth=1)
if "best_ask" in q.columns and len(q):
    plt.plot(q["i"], q["best_ask"], label="best_ask", linewidth=1)
if "mid" in q.columns and (~q["mid"].isna()).any():
    q_mid = q.dropna(subset=["mid"])
    plt.plot(q_mid["i"], q_mid["mid"], label="mid", linewidth=1.5)
if "price" in t.columns and len(t):
    plt.plot(t["i"], t["price"], ".", label="trades", markersize=4)

plt.title("Price over time")
plt.xlabel("event index")
plt.ylabel("price")
plt.legend()
plt.tight_layout()
plt.savefig(args.out, dpi=160)
print(f"[plot_price] saved -> {args.out}")
if not args.no_show:
    plt.show()
