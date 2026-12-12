# Limit order book simulator

[![CI](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml/badge.svg)](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml)

A C++20 matching engine with price–time priority. Replay the same orders
through three price-level data structures and compare every fill, quote
and order event.

## Who gets filled first?

Two sellers offer four and three units at $100.05, in that order. The
first seller raises their quantity to six. A buyer takes five units.

Under this simulator's rules, increasing size loses queue priority.
Seller 2 fills all three units first. Seller 1 fills the other two.
A subsequent fill-or-kill order for five cannot trade against the four
units left on the book.

Try the [six messages](data/sample_orders.txt) with CMake 3.16+ and a
C++20 compiler such as Clang or GCC. Python 3 enables the replay tests.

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

The [replay test](tests/test_replay.py) generates 50,000 orders and order
changes, then adds malformed input and a fill-or-kill order. It compares
trades, three-level quotes and event logs byte for byte across the map,
flat and ladder backends and a four-worker run with asynchronous output.

On ARM64 macOS, the ladder handled about 11 million operations per second
in two synthetic single-threaded tests. Its price range is fixed in advance.
The [benchmark results](results/README.md) include the workload, all 30
measurements and the cost of that constraint. Timing excludes input parsing
and output.
