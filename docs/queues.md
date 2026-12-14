# Can the right depth hide the wrong fill?

Yes. In the [ten-level replay](historical.md), all displayed prices
and quantities matched. In AAPL rows 52,629–52,632, 18 shares remained
on the bid at $585.06. A new order joined for 16 shares. Those 16 traded
before the older 18. A book removing the first 16 shares in FIFO order
would show the same size after that trade, with different owners.

The sample establishes the sequence of reported messages. It cannot
tell us why this happened. Changing the engine's FIFO rule to fit these
examples would need additional evidence.

## Check every visible execution

The [per-price audit](../scripts/audit_fifo.py) follows every order
whose addition is visible and discards its history if the price leaves
the ten-level window. An incoming level can contain shares whose order
IDs are unknown. The audit keeps that volume separate and checks
individual reductions against the remaining displayed quantity.

| After the seed row | [AAPL](../results/aapl-fifo.json) | [GOOG](../results/goog-fifo.json) |
| --- | ---: | ---: |
| Visible executions | 23,658 | 7,764 |
| Maker addition unseen | 3,551 | 815 |
| Oldest known maker, no unknown shares ahead | 20,082 | 6,944 |
| An older identified order remained at that price | 25 | 5 |
| Older shares still present at the end of that timestamp | 20 | 2 |

The last row is a subset of the preceding one. The 30 conflicts involve
25 distinct executed orders. All have distinct arrival times from the
oldest known order ahead. Processing executions with the same timestamp
as a single batch would still leave 22 conflicts. The all-join study below flags the same 25 distinct makers.

A [May 2012 Nasdaq filing](https://www.sec.gov/files/rules/sro/nasdaq/2012/34-67024.pdf)
describes orders whose displayed and ranked prices can differ. This
is one possible explanation. The [six message fields](https://php.lobsterdata.com/info/DataStructure.php)
cannot establish an order's private ranking price or specific handling
instructions. Treat the conflicts as limits of the display-only model,
without inferring an exchange error.

## Following every join at the existing best price

The [tracker](../scripts/queue_study.py) follows each new order joining a
nonempty best level, including overlapping orders. It stops at the first
visible fill, cancellation (including a partial cancellation), loss of
visibility, FIFO conflict or end of the sample. The original one-at-a-time
rule followed 12,579 orders and skipped arrivals during longer waits.
Following every eligible join captures 32,029 on the same date.

| Terminal outcome | [AAPL](../results/aapl-queue.json) | [GOOG](../results/goog-queue.json) |
| --- | ---: | ---: |
| First visible fill consistent with FIFO | 4,129 | 1,559 |
| Partial or full cancellation first | 15,974 | 9,754 |
| Price left the ten-level window | 406 | 167 |
| Tracking stopped on a FIFO conflict | 28 | 9 |
| Open at end | 1 | 2 |
| **Orders followed** | **20,538** | **11,491** |

The counts answer three different questions. A single execution can stop
several tracked orders. One maker can also execute more than once. AAPL
order 46741010 trades in three parts at rows 35,345–35,347. Across both
stocks there are 37 stopped trackers, 30 conflicting execution rows in
the independent audit and 25 distinct executed makers (20 AAPL, 5 GOOG).
Do not count overlapping observations as independent trials.

## Where was the cancellation?

Start with displayed shares already at the level. Subtract visible executions
and estimate how much of each cancellation was ahead. Use the IDs of other
orders only to check those estimates against observed removals. Orders
added later join behind the tracked order under the FIFO assumption.

The optimistic bound removes shares ahead first and implied a premature
fill on 430 AAPL and 180 GOOG joins. The pessimistic bound removes shares
behind first and missed 243 AAPL and 111 GOOG first fills. Both counts
exclude trackers stopped by a conflict. An estimated fill creates no trade.

For the [queue model](https://hft.readthedocs.io/en/latest/_modules/hftbacktest/models/queue.html),
let F and B be estimated shares ahead and behind, excluding the tracked
order. The fraction assigned behind is `p = w(B) / (w(B) + w(F))`.
Remove `size × (1 − p)` from F and clip to the remaining shares. Compare
linear, square root, square and log(1 + size) weights with the two bounds.
This uses event-by-event reductions with known event type, so it does
not apply directly to net changes between periodic snapshots.

After each cancellation of another order at the level, score the absolute
error in estimated shares ahead for each still-active tracker. This gives
27,364 AAPL and 15,215 GOOG measurements. Long waits and busy levels
receive more weight. The optimistic bound had the smallest mean error on
both samples. See the [later BX comparison](bx-queue.md) for a separate
test across dates.

## What happened after visible executions?

For a resting buyer, the markout is the future midpoint minus the
execution price. Reverse the sign for a seller. Use the last observed
quote at or before the horizon, including ties in file order. Exclude
horizons after the final observation. Weight by executed shares.

| All visible executions after initialization | AAPL | GOOG |
| --- | ---: | ---: |
| 1-second markout, cents per share | +0.273 | +2.153 |
| 10-second markout, cents per share | −0.721 | +0.330 |
| 10-second eligible executions | 23,580 | 7,703 |

For AAPL at ten seconds, the maker's execution price was 4.970 cents
better than the pre-fill midpoint. The midpoint then moved 5.692 cents
against the maker on average. This measures exposure to unfavorable movement.
Fees, rebates, hedging and any market response to a hypothetical new
order are absent.

[Moallemi and Yuan](https://moallemi.com/ciamac/papers/queue-value-2016.pdf)
connect queue position to execution and adverse selection. In the
tracked sample, ten-second first-fill markouts for 1–100 versus over
100 shares ahead at entry were +0.419 versus −3.159 cents for AAPL
and −0.047 versus −1.479 cents for GOOG. Queue size, market conditions
and fill selection vary together. One day cannot establish causality.

## Reproduce

Use the [historical inputs](historical.md#reproduce) and the same
`m` and `b` paths. The depth check runs before any measurement.

```sh
python3 scripts/audit_fifo.py "$m" "$b"
python3 scripts/queue_study.py "$m" "$b"
```
