# Replaying orders

## Text input

Use one line per message and a single trading day. Times have one-second
resolution. Input order breaks ties. Blank lines and lines starting with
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

```sh
python3 scripts/regress_lobster.py --messages Message.csv --orderbook OrderBook.csv \
  --depth 2 --tolerance 0
```

The comparison requires a feed starting from an empty book, with IDs and
sizes in the supported signed 32-bit range. It checks prices and displayed
sizes at each supported update against the corresponding source row.
Visible executions reduce resting size. Hidden executions, cross trades
and halt markers are skipped. This checks visible depth only.

Use `./build/orderbook_simulator --help` for risk limits, output paths and
queue settings. Install `requirements.txt` for plotting and YAML configuration.
