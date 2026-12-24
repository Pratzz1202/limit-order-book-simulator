# When does queue rank change a market maker's decisions?

**The rank rule did not establish a cash advantage.** Across 200 matched ten-minute sessions the queue-aware policy (S4) earned 27.63¢ more per session than linear skew (S2). The paired 95% simulation interval ran from −26.21¢ to +80.70¢. Mean squared inventory rose by 4.12 shares² [1.89, 6.34]. All sessions ended flat.

Only 1,016 of S4's 24 million side decisions called for a same-price cut. S4 retained priority 1,010 times. Against a simpler policy that always retained priority, it issued **six different instructions and changed terminal cash in zero sessions**. Removing the shared size cap at 40 shares eliminated every S4 versus S2 instruction difference. A partial fill alone shrinks the live order at least as fast as the linear target falls.

## Baseline

Each policy runs alone on common shocks in four synthetic regimes. Cash starts at zero, includes forced liquidation and fees, and is in cents per session. Exposure includes flat periods. Fill rate is maker shares filled divided by all accepted resting shares, including replacement orders. Uptime measures the fraction of two-sided quote time with a live order.

| Policy | Mean cash (¢) | Mean q² (shares²) | Fill rate | Uptime | Zero-fill sessions |
| --- | ---: | ---: | ---: | ---: | ---: |
| S1 symmetric | 9,803.85 | 885.71 | 31.18% | 99.12% | 0 |
| S2 linear size | 9,523.02 | 750.57 | 31.51% | 99.13% | 0 |
| S3 Avellaneda–Stoikov | 32.68 | 8.42 | 0.045% | 99.90% | 119 |
| S4 queue-aware | 9,550.65 | 754.69 | 31.56% | 99.13% | 0 |
| S5 queue and imbalance | 5,062.33 | 724.29 | 16.43% | 96.98% | 0 |

S3 was usually resting far from the touch. Its small exposure largely reflects inactivity. Allowing passive spread improvement still left 119 zero-fill sessions. S2 reduced mean q² by 135.14 shares² relative to S1 and gave up 280.82¢ per session.

**The imbalance filter removed high-fill opportunities.** S5 withheld 2.49% of decisions. Blocking independent 100 ms intervals at development-set rates withheld 2.48%. S5 earned 3,813.47¢ less per session than that random control and reduced mean q² by 44.10 shares². The control matches approximate time withheld, not queue position, traded volume or inventory risk.

| S4 at order acceptance | Orders | Next move favorable | First fill within 1 s | Mean signed drift 1 s after first fill |
| --- | ---: | ---: | ---: | ---: |
| Signed imbalance ≤ −1/3 | 52,312 | 46.58% | 67.07% | −0.087¢ |
| Other valid books | 1,115,244 | 36.01% | 31.25% | −0.111¢ |

These are descriptive groups, using the last delivered snapshot at admission. Direction uses the next valid change in the external midpoint and excludes gaps. A cancellation before the first fill counts as a miss. Drift uses only first fills within one second with valid reference and horizon. The separate share-weighted 1/5/10 s markouts include every eligible fill.

## What the comparison identifies

The [one-decision experiment](market-making.md) holds starting queues fixed. Here an early fill changes future orders, inventory and background liquidity. The 293,797 different S4 versus S2 instructions (1.22%) include all subsequent divergence. The mean cash difference cannot be divided by the number of cuts to price a queue position.

| Change from baseline | S4 minus S2 cash (¢) | Paired 95% interval (¢) |
| --- | ---: | ---: |
| None | +27.63 | [−26.21, +80.70] |
| No shared size rule | 0.00 | [0.00, 0.00] |
| No jump-linked takers | +8.19 | [−39.03, +56.76] |
| Zero delays | −37.75 | [−95.47, +22.05] |
| Entry delay 1 ms | +54.73 | [+7.78, +101.64] |
| Cancel or reduce delay 1 ms | −26.01 | [−74.53, +23.08] |

The effect changes sign across delays. Only the baseline S4 minus S2 contrast is primary. The other comparisons are exploratory and intervals have no multiple-testing adjustment. With baseline timing, immediate reset and sequential replacement changed no terminal cash outcomes.

**Limits.** The background model restores five levels every 20 ms and skips passive orders that would cross. S4 blocked 1,968,875 attempted background posts across 200 sessions. The mean external spread was 1.071 ticks with S4 and 1.016 without the maker. An order can hold back the simulated market. This mechanism and the imposed jump-linked flow limit any interpretation of the cash levels. These results provide no evidence of live profitability.

## Protocol

- The [session driver](../research/market_making/strategies.cpp) starts at zero inventory with 60 seconds of warmup and 600 seconds of quoting. Timers run every 10 ms. Both sides use the same delivered snapshot, including pending or idle decisions. Count different outgoing command, price or quantity at each side and timer. Two idle commands match. The clock gives external events priority. After cutoff allow 50 ms to drain, then sweep external depth. An incomplete liquidation blocks the affected cash comparison. Continue the unswept book for markouts.
- All policies use a 100-share hard cap and 20-share clip. Leave partial fills alone. Repricing cancels, waits for confirmation, then sends at the new price with at most the surviving quantity. A terminal order cannot reappear. On side s (+1 bid, −1 ask), cap target size at five when s·q reaches 40 and release at 20. Disable this rule for the no-overlay run. Invalid books trigger cancellation.
- [S1](../research/market_making/policies.cpp) joins the external best. S2 targets `20 − floor(max(s·q, 0) / 5)`. S1–S3 cancel and rejoin on a same-price reduction. S4 uses S2 sizes and keeps priority when delivered volume ahead is no larger than volume behind and s·q < 60. An unconfirmed rank triggers rejoining. S5 also withdraws when s·(B−A)/(B+A) ≤ −1/3, resuming strictly above −1/6. B and A exclude the maker.
- S3 uses [Avellaneda and Stoikov, equations 29–30](https://math.nyu.edu/~avellane/HighFrequencyTrading.pdf). In ticks, `r = m − (q/20)γσ²τ` and `h = γσ²τ/2 + log1p(γ/k)/γ`. Round r−h down and r+h up. Clip at the external touch, or one tick short of crossing in the improvement run. Use γ = 0.05, k = 1.5, and τ capped at 30 seconds. Update σ² once per second from 60 completed squared one-second delivered midpoint changes. An invalid sample restarts that window. These are scenario parameters.
- Four controls use S2 with always-keep, immediate reset or the imbalance filter alone, and S4 with random withholding. Fit bid and ask block probabilities once on S5 seeds 0–19 pooled over regimes (2.4816% and 2.4954%). Score seeds 2000–2049. The [settings](../config/market-making/strategies.json) and [fee and delay vectors](../config/market-making/priority.json) specify 80 development and 8,800 test sessions. The latter include 1,000 baseline sessions for the five policies. Fees are rescored on identical fills because the policies ignore fees.
- Compare matched sessions first. For intervals, resample 50 entire seed groups with replacement 10,000 times, keeping all four regimes together. Report the 2.5th and 97.5th percentiles. Median, 5th percentile and worst case refer to individual paired sessions. Uncertainty reflects the chosen generator only.

## Reproduce

Use a fresh output path for each run. The full raw session file stays in the build directory.

```sh
cmake -S . -B build-mm -DCMAKE_BUILD_TYPE=Release -DORDERBOOK_WERROR=ON
cmake --build build-mm -j 4
ctest --test-dir build-mm --output-on-failure
python3 scripts/run_strategies.py --out build-mm/benchmark --jobs 4
python3 scripts/summarize_strategies.py build-mm/benchmark --out build-mm/tables
```

Compare the session digest in [manifest.json](../results/market-making/strategies/manifest.json). The binary digest can differ across builds. [policies.csv](../results/market-making/strategies/policies.csv) reports the levels and [contrasts.csv](../results/market-making/strategies/contrasts.csv) the paired differences. Blank cells indicate missing coverage or an uncomputed interval. The `cuts` column counts same-price decisions, while `venue_cuts` includes size changes during repricing. The `adverse_` columns refer to the signed imbalance threshold at admission.

For an audit, the following short session sends decisions and fills to standard error. Decision fields are policy, nanoseconds, side, confirmed position, remaining, target, command, price, quantity and withholding flag. Commands 0–6 are idle, post, pull, reprice, keep, reset and rejoin. Fill rows start with `fill`, then policy, nanoseconds, signed shares, ledger price and role (0 maker, 2 exit).

```sh
build-mm/strategy_study map 0 7 2 1 1 50 100 100 100 24816 24954 1 S4
```
