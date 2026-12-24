# Limit Order Book Simulator

[![CI](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml/badge.svg)](https://github.com/Pratzz1202/limit-order-book-simulator/actions/workflows/ci.yml)

A C++20 matching engine and market-microstructure research harness supporting continuous price-time matching, call auctions, pre-trade risk controls, deterministic session recovery, and binary Nasdaq TotalView-ITCH 5.0 replay.

## Architecture & Guarantees

The library enforces a strict acyclic dependency DAG (`domain <- feed, io <- app <- runtime`, checked in CI by `scripts/check_layering.py`):

- **Matching core (`domain/`)**: Integer fixed-point tick prices, intrusive doubly-linked FIFO queues over a Structure-of-Arrays (`OrderStore`) slab, and three interchangeable price-level backends — red-black tree (`map`), sorted flat vector (`flat`), and a 2-level 64-bit occupancy-bitmap direct ladder (`ladder`). Supports `LIMIT`, `MARKET`, `GTC`/`IOC`/`FOK`/`DAY`/`GTD`, iceberg reserves, `PRIMARY`/`MID` pegs, self-trade prevention, and call auctions.
- **Feed decoding (`feed/`, `tools/itch_replay.cpp`)**: Text/CSV event parser plus a streaming C++ binary Nasdaq ITCH 5.0 decoder (`R`, `A`, `F`, `E`, `C`, `X`, `D`, `U`) at ITCH's native 4-decimal tick scale.
- **Application & recovery (`app/`)**: Pre-trade risk checks (max size, max notional, price bands, self-trade prevention, book-wide and per-owner order-to-trade ratios) and deterministic `Checkpoint::save` / `Checkpoint::load` that restores FIFO priority, hidden reserves, expiry queues, and risk counters.
- **Runtime & I/O (`runtime/`, `io/`)**: Per-symbol sharding over lock-free SPSC ring buffers (`SpscQueue`), optional asynchronous CSV writers, and full structural invariant validation (`OrderBook::checkInvariants`).

## Quick Start

Requires CMake 3.16+ and a C++20 compiler (Clang or GCC). Python 3.9+ enables the differential and replay test suites.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Continuous matching example

In [`data/sample_orders.txt`](data/sample_orders.txt), two sellers offer 4 and 3 units at $100.05 in that order; seller 1 increases size to 6 (losing FIFO priority), a buyer takes 5 (filling seller 2's 3 units first, then 2 from seller 1), and a subsequent FOK buy for 5 is canceled unfilled (`NO_LIQUIDITY`) with zero partial fills:

```sh
./build/orderbook_simulator data/sample_orders.txt --check-invariants-every 1
cat data/trades.csv
```

```csv
seq,symbol,timestamp,price,qty,buy_id,sell_id
6,DEFAULT,09:30:03,100.05,3,3,2
6,DEFAULT,09:30:03,100.05,2,3,1
```

### Binary Nasdaq ITCH 5.0 replay

Replay a standard 2-byte big-endian length-prefixed ITCH 5.0 feed directly into any backend:

```sh
./build/itch_replay path/to/itch50.bin --symbol AAPL --backend flat --check-invariants-every 10000
```

Use `--strict-unique-refs` to check reference uniqueness across every consumed
message, including filtered-out symbols. This requires memory proportional to
the number of order references seen. The default tracks live references only.
The tool reconstructs displayed depth. It does not reconstruct trade prices or
aggressor identities from execution messages.

### Deterministic checkpoint & recovery

```sh
./build/orderbook_recover record data/sample_orders.txt 4 build/session
./build/orderbook_recover resume build/session
```

Both commands print identical FNV-1a checksums across trades, quotes, events, and final state. See [`docs/recovery.md`](docs/recovery.md) for the recovery contract, [`docs/installation.md`](docs/installation.md) for CMake `find_package` integration, and [`CONTRIBUTING.md`](CONTRIBUTING.md) for development standards.

## Verification & Benchmarks

- **Differential matching ([`tests/test_matching.py`](tests/test_matching.py))**: 50,000 randomized messages cross-checked against an independent Python reference model, including fill IDs and 3 levels of depth.
- **Exhaustive auction verification ([`tests/test_auction.cpp`](tests/test_auction.cpp))**: 5,097 synthetic books per backend verified against an exhaustive price search and independent fill allocator.
- **Cross-backend & sharded parity ([`tests/test_replay.py`](tests/test_replay.py))**: Bit-for-bit output parity across `map`, `flat`, `ladder`, and 4-worker sharded runs.
- **Performance & honest trade-offs**:
  - Single-pass auction clearing on a 2,047-level ladder runs in 82 µs on Apple M3 (down from 13.73 ms with repeated queue scans).
  - Preallocated books eliminate steady-state order-slot and index-node heap allocations within reserved capacity (growth/rehash, unseen risk owners, and expiry maps can still allocate); see [`results/latency.md`](results/latency.md), [`results/profile.md`](results/profile.md) (54M timed ops + hardware counters), and [`results/scaling.md`](results/scaling.md) for full distributions, slower cases, memory footprints, and reproduction commands.

## Does keeping queue priority pay?

In a [controlled size-reduction study](docs/market-making.md), retaining priority
increased inventory exposure. In the primary fixed-flow case, only 10 of 200
seeds changed terminal cash. The experiment separates losing queue rank from
waiting for a replacement to arrive.

In [ten-minute strategy simulations](docs/market-making-strategies.md), the
queue-aware rule differed from always retaining priority just six times in
24 million side decisions. None changed terminal cash.

## Empirical Microstructure Studies

- **Historical depth reproduction ([`docs/historical.md`](docs/historical.md), [`docs/queues.md`](docs/queues.md))**: All three backends matched 10,817,087 price-and-size pairs on June 21, 2012 AAPL/GOOG LOBSTER samples (excluding opening snapshots and 149,013 newly visible levels). An order-ID audit also documented 30 executions where a known older order remained at the same displayed price, illustrating why depth matching alone cannot prove fill-level priority.
- **Queue-position & execution-rate models ([`docs/bx.md`](docs/bx.md), [`docs/bx-queue.md`](docs/bx-queue.md), [`docs/sessions.md`](docs/sessions.md), [`docs/quote-flow.md`](docs/quote-flow.md))**: Out-of-sample evaluations on four Nasdaq BX dates and 59 sessions, reporting both improvements and negative/null results transparently.
- **Auction tie-breaking sensitivity ([`docs/auctions.md`](docs/auctions.md))**: `./build/auction_study` quantifies how often price tie-breaking rules change clearing prices across 3,888 crossing books (396 ties after volume maximization and imbalance minimization).

[Research & model limits](docs/research.md) · [Replay formats & CLI](docs/replay.md) · [Install & C++ API](docs/installation.md) · [MIT License](LICENSE)
