"""Reconcile unique IDs from orderbook_gen with the engine's events and trades."""

from collections import Counter
import csv
from pathlib import Path
import sys


def check_generated(folder):
    # An order remains in the generator's sample after a fill. A zero balance
    # identifies such a target. Remove cancelled IDs so a second cancel fails.
    remaining = {}
    stale = Counter()
    events_path = folder / "events.csv"
    trades_path = folder / "trades.csv"
    with trades_path.open(newline="") as tape, events_path.open(newline="") as events:
        trades = csv.DictReader(tape)
        trade = next(trades, None)
        for row in csv.DictReader(events):
            seq = int(row["seq"])
            event, symbol = row["event"], row["symbol"]
            key = symbol, row["order_id"]
            if row["status"] == "REJECT":
                if event == "PARSE":
                    continue  # the replay test includes a deliberately malformed line
                if (row["reason"] != "UNKNOWN_ID" or event not in ("CANCEL", "MODIFY")
                        or remaining.get(key) != 0):
                    raise AssertionError(f"unexpected rejection at {seq}: {row}")
                stale[event] += 1
                continue
            if event == "ADD":
                if key in remaining:
                    raise AssertionError(f"duplicate generated ID at {seq}")
                remaining[key] = int(row["qty"])
            elif event in ("MODIFY", "CANCEL"):
                if remaining.get(key, 0) <= 0:
                    raise AssertionError(f"{event} on inactive ID at {seq}")
                if event == "MODIFY":
                    remaining[key] = int(row["new_qty"])
                else:
                    left = remaining.pop(key)
                    if row["reason"] == "NO_LIQUIDITY" and left != int(row["qty"]):
                        raise AssertionError(f"wrong cancelled quantity at {seq}")
            else:
                raise AssertionError(f"unexpected generator event {event}")
            while trade and int(trade["seq"]) == seq:
                qty = int(trade["qty"])
                if trade["symbol"] != symbol or qty <= 0 or event not in ("ADD", "MODIFY"):
                    raise AssertionError(f"invalid trade at {seq}")
                for field in ("buy_id", "sell_id"):
                    target = symbol, trade[field]
                    if remaining.get(target, 0) < qty:
                        raise AssertionError(f"overfill or unknown ID at {seq}")
                    remaining[target] -= qty
                trade = next(trades, None)
        if trade:
            raise AssertionError(f"unmatched trade at {trade['seq']}")
    return stale


if __name__ == "__main__":
    print(dict(check_generated(Path(sys.argv[1]))))
