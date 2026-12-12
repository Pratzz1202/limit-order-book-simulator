import argparse
import os
import subprocess
import sys
import pandas as pd
import numpy as np

def compare_csv(actual_path, golden_path, tol):
    a = pd.read_csv(actual_path)
    g = pd.read_csv(golden_path)

    if "seq" in a.columns and "seq" not in g.columns:
        a = a.drop(columns=["seq"])
    if "seq" in g.columns and "seq" not in a.columns:
        g = g.drop(columns=["seq"])

    if len(a) != len(g):
        return False, f"length mismatch: actual={len(a)} golden={len(g)}"

    for col in g.columns:
        if col not in a.columns:
            return False, f"missing column in actual: {col}"
        av = a[col]
        gv = g[col]
        if np.issubdtype(gv.dtype, np.number) and np.issubdtype(av.dtype, np.number):
            if not av.isna().equals(gv.isna()):
                return False, f"col {col} missing values differ"
            diff = (av - gv).abs()
            if diff.max() > tol:
                return False, f"col {col} max diff {diff.max()} > tol {tol}"
        else:
            if not (av.fillna("") == gv.fillna("")).all():
                return False, f"col {col} string mismatch"

    return True, "ok"

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--input", required=True)
    p.add_argument("--engine", default="./build/orderbook_simulator")
    p.add_argument("--workdir", default="data")
    p.add_argument("--tick-scale", type=int, default=100)
    p.add_argument("--quotes-golden", default="")
    p.add_argument("--trades-golden", default="")
    p.add_argument("--events-golden", default="")
    p.add_argument("--tolerance", type=float, default=1e-6)
    p.add_argument("--engine-arg", action="append", default=[])
    args = p.parse_args()

    if not any([args.trades_golden, args.quotes_golden, args.events_golden]):
        p.error("provide at least one golden CSV")
    os.makedirs(args.workdir, exist_ok=True)
    quotes = os.path.join(args.workdir, "golden_quotes.csv")
    trades = os.path.join(args.workdir, "golden_trades.csv")
    events = os.path.join(args.workdir, "golden_events.csv")

    cmd = [args.engine, args.input,
           "--quotes-csv", quotes,
           "--trades-csv", trades,
           "--events-csv", events,
           "--tick-scale", str(args.tick_scale)]
    if args.engine_arg:
        cmd.extend(args.engine_arg)
    subprocess.check_call(cmd)

    ok = True
    if args.quotes_golden:
        good, msg = compare_csv(quotes, args.quotes_golden, args.tolerance)
        print(f"[golden] quotes: {msg}")
        ok = ok and good
    if args.trades_golden:
        good, msg = compare_csv(trades, args.trades_golden, args.tolerance)
        print(f"[golden] trades: {msg}")
        ok = ok and good
    if args.events_golden:
        good, msg = compare_csv(events, args.events_golden, args.tolerance)
        print(f"[golden] events: {msg}")
        ok = ok and good

    if not ok:
        sys.exit(1)

if __name__ == "__main__":
    main()
