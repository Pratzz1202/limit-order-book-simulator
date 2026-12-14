# Replaying orders

## Text input

Use one line per message and a single trading day. Event times accept
up to nine fractional digits, such as `09:30:00.000000001`. The engine
retains those digits in its output. Session and expiry deadlines remain
whole seconds. Input order breaks ties. Blank lines and lines starting with
`#` are ignored but count toward the source line number (`seq`).

```text
09:30:00 LIMIT BUY 100.25 50 id=123 tif=GTC symbol=AAPL owner=trader1
09:30:01 LIMIT SELL 100.30 40 id=124 tif=DAY symbol=AAPL
09:30:02 LIMIT BUY 99.90 10 id=125 tif=GTD gtd=15:45:00 symbol=AAPL
09:30:03 MARKET SELL 25 id=126 symbol=AAPL
09:30:04 MODIFY id=123 price=100.15 qty=20 symbol=AAPL
09:30:05 CANCEL id=123 symbol=AAPL
```

Use positive integer IDs. A new order can omit its ID. Symbols default to
`DEFAULT`. Prices convert to integer ticks, with 100 ticks per currency
unit by default. Set `--tick-scale 10000` for four decimal places.

| Field | Meaning |
| --- | --- |
| `tif` | GTC, IOC, FOK, DAY or GTD. GTD requires `gtd=HH:MM:SS`. |
| `owner` | Participant ID for self-trade prevention and owner limits |
| `peak` or `display` | Visible portion of an iceberg order |
| `peg` | MID or PRIMARY, with an optional `peg_offset` |

## Compact CSV

```text
A,ts,id,side,price,qty[,tif[,symbol[,owner[,gtd[,peak[,peg[,peg_offset]]]]]]]
X,ts,id[,symbol]
M,ts,id,price,qty[,symbol]
O,ts[,symbol]
C,ts[,symbol]
```

The tags add a limit order, cancel, modify, open an auction and close an
auction respectively. Use text input for market orders.

## Output

The simulator writes CSV files in `data/`. Join them using `seq` and
`symbol`. A message can produce several trades. An acknowledgement in
`events.csv` means the engine accepted a message. A terminal cancellation
reports any unfilled market, IOC or FOK quantity.

| File | Contents |
| --- | --- |
| `trades.csv` | Execution price, quantity, buyer and seller order IDs |
| `quotes.csv` | Best bid and ask, displayed sizes, spread and mid. Use `--quotes-all` for each update and `--quotes-depth N` for more levels. |
| `events.csv` | Message type, status, reason and order details |
| `latency.csv` | Time in nanoseconds spent processing a parsed event |

Depth snapshots from the simulator show visible levels only. For a
restartable single-writer session, use the [recovery tool](recovery.md).

## Multiple symbols

```sh
./build/orderbook_gen --n 50000 --out data/feed.txt --symbols AAPL,MSFT,GOOG
./build/orderbook_simulator data/feed.txt --threads 4 --quotes-depth 3 \
  --run-meta data/run_meta.json --check-invariants-every 5000
python3 scripts/merge_shards.py --input data/trades.csv --out data/trades.merged.csv
```

Each worker writes its own files, such as `trades.t0.csv`. Parse errors
go to `events.parse.csv`. Use a fresh output directory when changing worker
counts to avoid merging stale files. The run metadata reports queue drops,
parse rejects and the distribution of work across workers.

## External data

For a ten-level sample that starts with orders already resting, use
[historical depth replay](historical.md). It preserves source timestamps
and counts newly exposed prices separately.

For a complete stream starting from an empty book, use the ID-based converter.

```sh
python3 scripts/regress_lobster.py --messages Message.csv --orderbook OrderBook.csv \
  --depth 2 --tolerance 0
```

IDs and sizes must fit signed 32-bit integers. The regression checks
prices and displayed sizes at each supported update against the source row.
Visible executions reduce resting size. Hidden executions, cross trades
and halt markers are skipped. This checks visible depth only.

Use `./build/orderbook_simulator --help` for risk limits, output paths and
queue settings. Install `requirements.txt` for plotting and YAML configuration.

## Decoded ITCH CSV

`scripts/convert_itch_to_engine.py` accepts a decoded file with a unique
positive 32-bit order ID per live order. Supply replacements in
`new_order_id`, `new_price` and `new_qty`. Empty replacement fields
keep their old values. Use `D` for deletion and `X` for partial cancellation.
`E` and `C` require execution size and reduce resting depth. The conversion
cannot reproduce the original aggressor, execution price or trade identity.
The engine can independently match crossed input adds.

Prices must be exactly representable at the requested decimal precision.
Use a matching engine tick scale. On conversion failure the previous output
is preserved. Deletions outside the captured history and unrecognized
message types are ignored.

## Verify the synthetic workload

The generator samples cancellation and replacement targets from recently
submitted limit orders. A target may have filled already. The following
run checks that each rejected edit refers to an order with zero remaining
quantity. It also checks that neither side of any fill exceeds its balance.

```sh
mkdir -p build/replay
./build/orderbook_gen --n 500000 --seed 42 --out build/replay/orders.txt
./build/orderbook_simulator build/replay/orders.txt --check-invariants-every 5000 \
  --quotes-depth 3 --quotes-all --latency-csv - \
  --events-csv build/replay/events.csv --trades-csv build/replay/trades.csv \
  --quotes-csv build/replay/quotes.csv
python3 tests/check_generated.py build/replay
```

This input produced 159,448 trades, 471,145 quote rows and 500,000
event rows. All 15,989 rejected cancels and 12,866 rejected replacements
targeted fully filled orders. The map, flat and ladder outputs matched
the original map implementation byte for byte. The checker assumes the
generator's unique IDs and continuous trading. Use the independent
[matching test](../tests/test_matching.py) for a feed that edits only
live orders.

Quantities in CSV quotes, depth and the CLI summary use 64-bit totals.
For the C++ query methods, pass `int64_t` output variables for full size.
Legacy `int` output variables saturate at `INT32_MAX`.

## Repricing and provenance

A call auction freezes resting pegs until the close. Even when no orders
cross, the close applies the current non-pegged references before the
next trade. Orders that move join the tail of their new level. Simultaneous
moves follow the previous book's best-price and FIFO order on each side,
processing bids before asks. Numeric order IDs do not determine priority.

In run metadata, `git_commit` identifies the source HEAD at build time
and `runtime_git_commit` identifies the working directory's checkout.
Either may be `unknown`. Neither identifies uncommitted edits.
