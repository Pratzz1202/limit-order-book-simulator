import argparse
import json
import os
import subprocess
import sys

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", required=True, help="JSON or YAML config file")
    ap.add_argument("--engine", default="./build/orderbook_simulator")
    args = ap.parse_args()

    if not os.path.exists(args.config):
        print(f"[config] file not found: {args.config}", file=sys.stderr)
        sys.exit(1)

    def load_config(path):
        ext = os.path.splitext(path)[1].lower()
        with open(path, "r") as f:
            if ext in (".yml", ".yaml"):
                try:
                    import yaml  # type: ignore
                except Exception:
                    print("[config] YAML config requires PyYAML (pip install pyyaml)", file=sys.stderr)
                    sys.exit(1)
                return yaml.safe_load(f)
            return json.load(f)

    cfg = load_config(args.config)
    if not isinstance(cfg, dict):
        print(f"[config] expected mapping in {args.config}", file=sys.stderr)
        sys.exit(2)

    if "input" not in cfg:
        print("[config] missing required field: input", file=sys.stderr)
        sys.exit(1)

    cmd = [args.engine, cfg["input"]]
    known = {"input"}

    path_keys = {"trades_csv", "quotes_csv", "events_csv", "latency_csv", "run_meta"}

    def add_flag(flag, key):
        known.add(key)
        if key in cfg and cfg[key] is not None:
            val = str(cfg[key])
            if key in path_keys and val == "":
                val = "-"
            cmd.extend([flag, val])

    def add_bool(flag, key):
        known.add(key)
        if cfg.get(key, False):
            cmd.append(flag)

    add_flag("--trades-csv", "trades_csv")
    add_flag("--quotes-csv", "quotes_csv")
    add_flag("--events-csv", "events_csv")
    add_flag("--latency-csv", "latency_csv")
    add_flag("--tick-scale", "tick_scale")
    add_flag("--session-end", "session_end")
    add_flag("--backend", "backend")
    add_flag("--ladder-min", "ladder_min")
    add_flag("--ladder-max", "ladder_max")
    add_flag("--ladder-pad", "ladder_pad")
    add_flag("--ladder-pad-ticks", "ladder_pad_ticks")
    add_bool("--ladder-auto", "ladder_auto")
    add_flag("--order-pool-bytes", "order_pool_bytes")
    add_flag("--order-pool-orders", "order_pool_orders")
    add_flag("--order-pool-mb", "order_pool_mb")
    add_bool("--async-io", "async_io")
    add_flag("--async-io-capacity", "async_io_capacity")
    add_flag("--quotes-depth", "quotes_depth")
    add_bool("--quotes-all", "quotes_all")
    add_flag("--snapshot-every", "snapshot_every")
    add_flag("--snap-dir", "snapshot_dir")
    add_flag("--max-qty", "max_qty")
    add_flag("--max-notional", "max_notional")
    add_flag("--price-band-pct", "price_band_pct")
    add_flag("--max-otr", "max_otr")
    add_flag("--max-otr-owner", "max_otr_owner")
    add_flag("--otr-min-trades", "otr_min_trades")
    add_bool("--self-trade-prevention", "self_trade_prevention")
    add_flag("--threads", "threads")
    add_flag("--pin-cpu", "pin_cpu")
    add_flag("--pin-mode", "pin_mode")
    add_bool("--pin-quiet", "pin_quiet")
    add_flag("--io-mode", "io_mode")
    add_flag("--queue-capacity", "queue_capacity")
    add_flag("--queue-policy", "queue_policy")
    add_flag("--queue-backoff-us", "queue_backoff_us")
    add_flag("--progress-every", "progress_every")
    add_flag("--run-meta", "run_meta")
    add_bool("--keep-trades", "keep_trades")
    add_flag("--check-invariants-every", "check_invariants_every")
    add_flag("--numa-node", "numa_node")

    unknown = sorted(set(cfg) - known)
    if unknown:
        print(f"[config] unknown key(s) in {args.config}: {', '.join(unknown)}", file=sys.stderr)
        print(f"[config] recognised keys: {', '.join(sorted(known))}", file=sys.stderr)
        sys.exit(2)

    subprocess.check_call(cmd)

if __name__ == "__main__":
    main()
