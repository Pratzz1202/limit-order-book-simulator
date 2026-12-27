# Limit order book and matching engine

[![CI](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml/badge.svg)](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml)

A C++20 engine for continuous trading and call auctions. It matches orders by
price and time, replays Nasdaq data and restores queue priority after a restart.

**Can a book show the right prices and sizes but fill the wrong order?**
Yes. In one AAPL example, a new order for 16 shares traded while an older
18-share order stayed at the same price. A simple FIFO model would fill the
older order first. Either way, the quote shows 18 shares.
[See the four messages and the limits of the data](docs/queues.md).

| Question | Result |
| --- | --- |
| Do three C++ implementations agree with an independent model? | Trades and quotes matched a [Python reference](tests/test_matching.py) over 50,000 randomized events. |
| Does replay reproduce historical depth? | Each implementation matched [10,817,087 price and size pairs](docs/historical.md) across AAPL and GOOG on June 21, 2012. |
| How much does queue position matter? | Across [32,029 orders](docs/queues.md), assigning cancellations to the front first predicted 610 fills too early. Starting at the back missed 354 first fills. |
| How fast is auction clearing? | A single price sweep reduced the median close from [13.73 ms to 82 µs](results/scaling.md) on a synthetic 2,047-price ladder on Apple M3. |

## Run a trade

Build with CMake 3.16+ and a C++20 compiler. Python 3.9+ enables the
reference and replay tests.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
(cd build && ctest --output-on-failure)
./build/orderbook_simulator data/sample_orders.txt --check-invariants-every 1
cat data/trades.csv
```

In the [sample](data/sample_orders.txt), two sellers offer four and three
units at the same price. Seller 1 increases the order to six units and loses
priority. The next buyer takes all three units from seller 2 and two from
seller 1. A subsequent fill-or-kill order for five units finds only four
available and cancels without trading.

```csv
seq,symbol,timestamp,price,qty,buy_id,sell_id
6,DEFAULT,09:30:03,100.05,3,3,2
6,DEFAULT,09:30:03,100.05,2,3,1
```

## Replay and recovery

Checkpoint the same sample immediately after the size increase. Use a new
directory for each recording. Both commands should print identical checksums
for trades, quotes, events and final state.

```sh
./build/orderbook_recover record data/sample_orders.txt 4 build/session
./build/orderbook_recover resume build/session
```

For binary Nasdaq TotalView-ITCH 5.0 data, supply a file with a two-byte,
big-endian length before each message. The decoder rebuilds displayed depth
at four decimal places. Executions do not identify the aggressor here.

```sh
./build/itch_replay path/to/itch50.bin --symbol AAPL --backend flat --check-invariants-every 10000
```

The default checks live references. Add `--strict-unique-refs` to check every
reference seen, including filtered symbols, at the cost of retaining them.

[Recovery format](docs/recovery.md) · [Text and CSV inputs](docs/replay.md) · [C++ installation](docs/installation.md)

## Market data studies

- **Historical fills.** The [depth check](docs/historical.md) excludes the opening
  snapshots and 149,013 newly visible levels. A [separate order-ID audit](docs/queues.md)
  found 30 executions where an older known order remained at the same
  displayed price. Public messages cannot establish the reason.
- **Adverse selection.** Across 23,580 eligible AAPL executions in that session,
  the resting side averaged +4.97¢ per share against the pre-trade midpoint
  and −0.72¢ against the midpoint ten seconds later, before fees and rebates.
  [Calculation and sample selection](docs/queues.md#what-happened-after-visible-executions)
- **Out-of-sample checks.** An [intraday trade-count profile](docs/sessions.md)
  fitted on 20 sessions outscored a constant rate on 39 later sessions. The
  [execution-rate model](docs/bx.md) based on queue size improved on only one
  of four later AAPL dates. See also [cancellation assumptions](docs/bx-queue.md)
  and [simulated quote distributions](docs/quote-flow.md).
- **Auction rules.** Changing the final tie-break changed the clearing price
  in 396 of 3,888 crossing books on a [synthetic grid](docs/auctions.md).
  Run `./build/auction_study` without downloading market data.

## Engine design and tests

The book stores prices in integer ticks and maintains a FIFO queue at each
price. The same matching rules run on an ordered map, a sorted vector or
a fixed-range price ladder. The [order ID index](include/domain/orderbook.h)
maps each live ID to its order slot. [Allocation measurements](results/latency.md)
separate setup from repeated cancellations and inserts.

The engine supports iceberg and pegged orders, expiries, risk limits and
self-trade prevention. Symbols can run on separate workers. The
[replay test](tests/test_replay.py) compares merged trades, quotes and events
with a single-threaded run. The [auction test](tests/test_auction.cpp) checks
5,097 books per implementation against an exhaustive search and an
independent fill allocator.

[Matching rules and limits](docs/research.md) · [Storage benchmarks](results/README.md) · [CPU counters](results/profile.md) · [Replay measurement plan](docs/performance-plan.md)

[Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md) · [MIT license](LICENSE)
