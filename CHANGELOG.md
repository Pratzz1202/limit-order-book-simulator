# Changelog

## Unreleased

- Auction close updates peg prices even when no trade clears. Simultaneous
  moves preserve previous price and FIFO priority. This changes some fill
  identities compared with numeric ID ordering. Re-record sessions affected
  by the old rule before comparing journal seals.
- Run metadata distinguishes the build revision from the working directory.
- Decoded feed conversion checks quantities, live IDs and price precision
  before replacing output. Shard merging retains dotfile parse errors.
- The queue study follows all eligible best-price joins and compares
  cancellation models across five BX dates. Quote calibration now runs
  to each block boundary. Omit `--events` with `--calibrate`.
- The C++ library and tools can be installed with CMake. See the
  [consumer example](docs/installation.md).
- **Checkpoint format compatibility (`LOB2`):** Checkpoints now serialize the
  high-water event sequence number separately from `totalEvents` and bump the
  binary magic from `LOB1` to `LOB2`. Legacy `LOB1` checkpoints are rejected on
  load; re-record saved sessions before resuming.
