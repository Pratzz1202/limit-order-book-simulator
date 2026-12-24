# Restart a recorded session

The [recovery tool](../tools/recover.cpp) checkpoints a single-writer
engine after a chosen input line and records subsequent lines in order.
A second process restores the checkpoint and replays only the journal.
The original feed can be absent at restart.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/orderbook_recover record data/sample_orders.txt 4 build/session
./build/orderbook_recover resume build/session
```

Use a new destination for each recording. Both commands print the same
summary on success. The checkpoint above is just after seller 1 loses
priority. Restoring sellers by ID would give the next trade to the wrong
seller while leaving displayed depth unchanged.

To continue in the same session, supply only the new lines. The tool
verifies the old run before writing a fresh checkpoint and journal.
The original directory stays unchanged.

```sh
echo '09:30:06 MARKET SELL 5' > build/next.txt
./build/orderbook_recover extend build/session build/next.txt build/continued
./build/orderbook_recover resume build/continued
```

## What survives a restart?

- Each symbol's prices and FIFO queues, displayed and hidden quantities,
  peaks, owners, peg references, last trade price, auction mode and next
  automatic order ID.
- Expiries in their original order, including ties across different prices.
- Input line count, engine and book counters, per-owner and global risk
  counts and the last emitted quote for change detection.

The [codec](../src/app/checkpoint.cpp) writes symbols and owners in
sorted order using the versioned `LOB2` binary format (legacy `LOB1`
checkpoints are rejected; re-record saved sessions after upgrading). It
rebuilds the indexes directly without crossing orders or repricing pegs
against a half-loaded book. The new engine must pass its invariants and
serialize back to exactly the same bytes. Its pricing, session, backend,
ladder bounds and risk settings must match. Output handles, historical CSV
rows, old trade vectors and allocator addresses are outside the checkpoint.
Reattach writers before continuing.

## How to check it

The recording writes a snapshot and a sequence-numbered journal.
A final file named `seal` binds them to the uninterrupted run's line
count, final state and separate event, quote and trade row checksums
for the suffix. A failed comparison produces a nonzero exit. Comments,
blank lines and malformed input keep their original sequence numbers.

The [restart test](../tests/test_recover.py) splits a 19-line feed at
all 20 boundaries. It covers tied expiries, an iceberg refresh, a
replacement, auto IDs, rejects, a live peg and a crossed auction. It
also changes, truncates and swaps files between runs. The [C++ tests](../tests/test_main.cpp)
check restored risk decisions and FIFO on all three storage backends.

```sh
./build/orderbook_gen --n 500000 --seed 42 --symbols AAPL,GOOG,MSFT --out build/orders.txt
./build/orderbook_recover record build/orders.txt 350000 build/large-session
./build/orderbook_recover resume build/large-session
```

The 150,000-line suffix reproduced every recorded checksum. The CLI
uses default engine and risk settings. The C++ interface accepts custom
settings for sessions driven by `processLine`.

**Scope.** This is an offline replay check. The design follows the
[snapshot and journal approach described for LMAX](https://martinfowler.com/articles/lmax.html).
It rejects unsealed directories. FNV-1a checksums detect accidental
changes in trusted files. There is no authentication, power-loss
durability, live failover, coordinated checkpoint across workers or
guarantee of exactly-once delivery to external consumers.
