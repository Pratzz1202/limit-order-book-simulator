# Limit order book simulator

[![CI](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml/badge.svg)](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml)

A C++20 matching engine for continuous trading and call auctions. Replay
orders through three price-level data structures, check each fill against
an independent model and compare displayed depth with historical quotes.

## Who gets filled first?

Two sellers offer four and three units at $100.05, in that order. The
first seller raises their quantity to six. A buyer takes five units.

Under this simulator's rules, increasing size loses queue priority.
Seller 2 fills all three units first. Seller 1 fills the other two.
A subsequent fill-or-kill order for five cannot trade against the four
units left on the book.

Try the [six messages](data/sample_orders.txt) with CMake 3.16+ and a
C++20 compiler such as Clang or GCC. Python 3.9+ enables the replay tests.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/orderbook_simulator data/sample_orders.txt --check-invariants-every 1
cat data/trades.csv
```

```csv
seq,symbol,timestamp,price,qty,buy_id,sell_id
6,DEFAULT,09:30:03,100.05,3,3,2
6,DEFAULT,09:30:03,100.05,2,3,1
```

In `data/events.csv`, order 4 has an acknowledgement followed by a
cancellation with reason `NO_LIQUIDITY`. It produces no trade.

For use in another C++ project, see the [install and API example](docs/installation.md).
The source is available under the [MIT license](LICENSE). See
[contributing](CONTRIBUTING.md) for bug reports, support and tests.

## Can the engine reproduce historical quotes?

Each backend (`map`, `flat`, and `ladder` when run individually per the
[historical study](docs/historical.md#reproduce)) matched 10,817,087
price-and-size pairs in the AAPL and GOOG samples from June 21, 2012. This count excludes each opening snapshot and
149,013 newly visible levels. The [order ID audit](docs/queues.md)
found 30 executions where a known older order remained at the same
displayed price. Matching depth alone cannot verify who got filled.

Following [32,029 orders](docs/queues.md) that joined an existing best
price let us check queue estimates against actual cancellations.
On [four later BX dates](docs/bx-queue.md), the chosen rule beat
proportional weighting in five of eight stock-day comparisons. Two
were ties. Neither rule consistently beat the simple bounds.

## Does queue size predict executions?

A model fitted on one morning improved the [afternoon execution score](docs/historical.md)
for both stocks. On [four later Nasdaq BX dates](docs/bx.md), AAPL's
three queue bands beat a constant rate only once. GOOG had too few
executions to fit all three bands. The [59-session comparison](docs/sessions.md)
uses aggregate trade counts and answers a different question.

The [quote generator](docs/quote-flow.md) replays synthetic orders
through the engine. Updating execution odds every half-hour reduced
execution-share error on both stocks. Carrying forward the previous
share was more accurate, and the generator still missed the closing surge.

## When do auction rules change the price?

A buyer bids 101 for five units and a seller asks 99 for five. Either
submitted price clears all five units with zero imbalance. The simulator
chooses 101. How often does that final rule matter?

```sh
./build/auction_study
```

Of 3,888 synthetic books that traded on a three-price grid, 396 still
had a price tie after maximizing volume and minimizing absolute imbalance.
The [auction experiment](docs/auctions.md) shows how to measure the
difference by swapping the two sides and reflecting their prices.

## Can a restart change who trades next?

```sh
./build/orderbook_recover record data/sample_orders.txt 4 build/session
./build/orderbook_recover resume build/session
```

Both commands should print the same checksums. The [recovery test](docs/recovery.md)
restores FIFO order, reserve, expiry order and risk counters, then compares
the remaining trades, quotes, events and final state with the uninterrupted run.

## Matching rules

- Orders match the best available price first and use FIFO within a level.
  Reducing size at the same price preserves priority. Increasing size or
  changing price gives the order a new position.
- Fill-or-kill checks available liquidity, including iceberg reserve,
  before any execution. Immediate-or-cancel can fill partially.
- A replacement must pass risk checks before the old order is removed.
  Pegged orders use non-pegged prices as references.
- Each symbol belongs to one worker. Extra workers help only when
  symbols distribute across them. A single busy symbol still runs serially.

The [matching code](src/domain/orderbook.cpp) and [unit tests](tests/test_main.cpp)
cover continuous matching, auctions, expiry and order changes.
See the [replay guide](docs/replay.md) for input formats, outputs and sharding.

## Check correctness and performance

- [Continuous matching](tests/test_matching.py) checks 50,000 messages
  against a Python model, including fill IDs and three levels of depth.
- [Auction checks](tests/test_auction.cpp) compare 5,097 books per backend
  with an exhaustive price search and independent fill allocation.
- [Replay](tests/test_replay.py) compares complete outputs across the map,
  sorted vector, fixed-range ladder and a four-worker configuration.
  The [500,000-message example](docs/replay.md#verify-the-synthetic-workload)
  reconciles rejected edits with earlier fills.

The [allocation and latency study](results/latency.md) measures the cost
of canceling, replacing and reducing orders. Reusing ID index nodes
removed steady-state allocations in the reserved workloads. Small
books used more memory at setup, and some reductions got slower.
[Hardware counters and stress tests](results/profile.md) cover 54 million
timed operations and a two-million-message replay.

On an Apple M3, closing a synthetic 2,047-price auction on the ladder
took 82 µs after replacing repeated queue scans with a single price
sweep. The earlier implementation took 13.73 ms. Ordinary mixed traffic
showed no comparable improvement. The [benchmarks](results/scaling.md)
include slower cases, memory costs, raw trials and reproduction commands.

[Research and model limits](docs/research.md) · [Replay formats](docs/replay.md)
