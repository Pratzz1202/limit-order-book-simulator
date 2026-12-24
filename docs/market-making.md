# What is a place in the queue worth?

A maker is long 40 shares, first in line to buy another 20, with 40 shares behind. It wants only 10 more. Should it cut the order in place or cancel and rejoin? The experiment also reflects every bid as an offer for a maker short 40.

**Keeping priority increased exposure. The fixed-flow experiment could not resolve a cash advantage.** Keeping the quote earned 0.2025 cents more per decision than rejoining, with a paired 95% simulation interval of −0.0075 to +0.4500 cents. Only 10 of 200 seeds changed terminal cash. Canceling outright gave the smallest average loss. Every arm had to liquidate its starting inventory after 1.05 seconds.

## Results

These are synthetic one-decision episodes. Cash is in **cents per decision**, including fees and liquidation, measured relative to the initial midpoint value. The following fixed-flow results cover the calm regime, zero ahead and 40 shares of starting risk. Each of 200 seeds contributes a bid and its mirror. Each mirror has the same economic outcome.

| Action | Episodes with a maker fill | Mean cash | Time-weighted mean absolute position |
| --- | ---: | ---: | ---: |
| K · Cut to 10 in place | 394 / 400 | −39.5825 | 48.78 |
| Z · Cancel and reinsert immediately | 380 / 400 | −39.7850 | 47.39 |
| R · Wait for the cancel acknowledgement, then send | 380 / 400 | −39.7850 | 47.39 |
| P · Pull the quote | 0 / 400 | −35.6000 | 40.00 |
| U · Keep all 20 working | 394 / 400 | −43.4175 | 57.25 |

For K, execution edge contributed +4.7375 cents, inventory movement −3.5750, exit edge −25.8125 and fees −14.9325. A positive one-second maker markout (+0.412 cents per share) can coexist with a loss after exiting. The markout is a separate diagnostic.

| Contrast | Fixed external instructions | Interactive background |
| --- | ---: | ---: |
| K − Z, retaining rank | +0.2025¢ | +0.2525¢ |
| Z − R, time away and re-entry | 0.0000¢ | 0.0000¢ |
| K − R, 95% paired cash interval | [−0.0075, +0.4500]¢ | [+0.0825, +0.4850]¢ |
| K − R, change in time-weighted mean squared position | +124.86 shares² | +124.86 shares² |
| K − P, retaining a smaller quote versus pulling it | −3.9825¢ | −4.0825¢ |

Z uses adjacent cancel and add messages as a diagnostic. The 200 µs gap in R contained only two taker messages across 400 mirrored episodes. Neither changed the result. This sample has almost no power to measure the gap. [Timed tests](../tests/test_market_making.cpp) place sales just before, on and after re-entry. With no competitor at the price, a sale at 199 or 200 µs misses R, while one at 201 µs reaches it. External messages win ties.

## Protocol

- At $100.00 / $100.01, seed 0 or 40 shares ahead, 40 behind, 100 at the opposite best and five deeper levels per side. Start with 0, 40 or 80 shares in the direction of the resting order. Initial cash offsets the initial marked position. Cap absolute position at 100.
- The edit target is 10 or the remaining live quantity, whichever is smaller. A fully filled order stays terminal. Stop sending at one second, cancel, drain reports and sweep visible external depth at 1.05 seconds. An incomplete exit blocks the paired cash comparison. Every recorded run exited fully.
- [Flow generation](../research/market_making/flow.cpp) uses separate seeded streams for jumps, cancellations and market orders. Calm and volatile markets jump one tick at rates 1 and 8 per second with equal direction probabilities. Up and down regimes use 3 jumps per second with 60% and 40% up probabilities. On half the jumps an extra 20-share taker follows the direction. This is an assumed adverse-flow channel.
- Ordinary takers arrive at 20 per second, equally likely to buy or sell. Quantities 5, 20, 50 and 100 have probabilities 40%, 35%, 20% and 5%. There are 30 cancellation attempts per second. Every 20 ms, restore five external levels per side to 100 shares in clips up to 20 around the latent reference. Replenishment is passive. Both modes mark the book once per completed refresh. Intermediate cancels and adds within that refresh never enter the midpoint series.
- Fixed mode generates the same external instructions in a background-only book, then runs them through separate books with the maker. Interactive mode recomputes replenishment and cancellation targets in each book using common random shocks. Both use the [C++ matcher](../src/domain/orderbook.cpp). These are stress settings. No historical execution or profitability claim follows.
- A new order can prevent a background post from resting or leave a later cancellation without a live target. Skip and count these events. In fixed mode K had at least one such event in 86/400 primary episodes and R in 88/400. Interactive counts were 16 and 44. No affected episodes were removed. The two modes differ on seed 1197, which accounts for the entire 0.05-cent difference in mean K − R.
- Measure uncertainty by resampling 200 paired seed groups 10,000 times with seed 7401. The intervals describe simulation sampling noise. Paths, starting positions, reflected sides and arms sharing a seed are dependent. Pooling both sides makes the reported trend directions symmetric. Preserve the side field when studying directional exposure.

## Accounting and timing

[The scheduler](../research/market_making/clock.h) orders events by nanosecond, causal round, phase and sequence. Within a round external flow precedes order arrival, private reports, public data and decisions. A zero-delay child cannot execute before its cause. Baseline public feed, order entry, edit and private report delays are 50, 100, 100 and 100 µs. This experiment precommits the edit. Changing feed delay alone should have no effect.

[Order state](../research/market_making/orders.cpp) reserves pending exposure until the corresponding acknowledgement or fill report. Each side permits one in-flight action. Recheck the cap at the venue. The [ledger](../research/market_making/ledger.cpp) uses signed buys and sells, with one money unit equal to $0.00001. At every fill or price change it checks cash plus inventory value against summed execution edge, inventory revaluation and signed costs. Baseline passive cost is zero, exit cost 0.30 cents per share.

The mark is the external midpoint, excluding the maker. With missing depth, carry the previous mark for reconciliation and record elapsed invalid time. Omit markouts with missing reference or target. The forced liquidation trades against a separate copy of the visible book. Continue the unswept book to measure the signed difference between the execution and the prevailing midpoint at 1, 5 and 10 seconds. Weight by executed shares.

## Reproduce

Use CMake 3.16+, a C++20 compiler and Python 3.9+ with the standard library. Choose a fresh output directory.

```sh
cmake -S . -B build-mm -DCMAKE_BUILD_TYPE=Release -DORDERBOOK_WERROR=ON
cmake --build build-mm -j 4
ctest --test-dir build-mm --output-on-failure
python3 scripts/run_market_making.py --out build-mm/priority
```

The [configuration](../config/market-making/priority.json) specifies seeds, latency vectors and fee schedules. Each baseline uses 200 seeds × 4 regimes × 2 sides × 2 queue states × 3 inventories × 5 arms = 48,000 runs. The two baselines plus six primary-case sensitivities per mode give 120,000 rows. Fee changes rescore unchanged fills. Only the primary case receives bootstrap intervals.

- [summary.json](../results/market-making/summary.json) records the measured build, configuration, trial digest, primary metrics and sensitivities. [cells.csv](../results/market-making/cells.csv) gives paired differences with the first arm minus the second. Empty status means complete.
- The reviewed source is [7be3403](https://github.com/Pratzz1202/limit-order-book-simulator/commit/7be3403789b83fac74b656196000253b9a5850b7). The build label records the local checkout before the review edits. The reviewed code and the published source tree were compared byte for byte.
- The driver writes uncompressed `trials.jsonl` locally. Side +1 denotes a resting bid. Inventory is the unsigned initial exposure. Money fields use integer ledger units. Time integrals use nanoseconds and missing wait or gap times use −1. Counts of late shares include fills before an edit report. Re-entry creates a new accepted order and a fresh wait.
- Repeat with `--backend flat` or `--backend ladder` and a different output directory. All three produced identical trial bytes on the recorded build. Compare the trial digest across backends. Compiler and revision metadata may change. The random time transformation uses the host math library.
