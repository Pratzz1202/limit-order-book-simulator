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
as a single batch would still leave 22 conflicts. All nine cases in
the smaller tracking study below are included.

A [May 2012 Nasdaq filing](https://www.sec.gov/files/rules/sro/nasdaq/2012/34-67024.pdf)
describes orders whose displayed and ranked prices can differ. This
is one possible explanation. The [six message fields](https://php.lobsterdata.com/info/DataStructure.php)
cannot establish an order's private ranking price or specific handling
instructions. Treat the conflicts as limits of the display-only model,
without inferring an exchange error.

## Following one order per side

The [study](../scripts/queue_study.py) follows an actual new order when
it joins an existing best price. It tracks one order per side at a time.
Start with the displayed quantity immediately before entry. Orders added
later at that price sit behind it under FIFO. Use their IDs to distinguish
removals ahead from removals behind. Stop at the first visible fill,
any cancellation of the tracked order, loss of visibility, a conflict
with FIFO, or the end of the file.

| Outcome | [AAPL](../results/aapl-queue.json) | [GOOG](../results/goog-queue.json) |
| --- | ---: | ---: |
| Orders followed | 8,482 | 4,097 |
| First visible fill consistent with FIFO | 1,918 | 651 |
| Partial or full cancellation first | 6,411 | 3,399 |
| Price left the ten-level window | 144 | 46 |
| Observed ID conflicted with FIFO | 9 | 0 |
| Open at end | 0 | 1 |

These nine conflicts have row numbers and IDs in the AAPL tracking results.
They remain in the all-execution analysis. They are excluded from
estimates that require a FIFO queue position. Long waits block other
entries on the same side, so these counts cannot estimate an arbitrary
order's fill probability.

## How much does the cancellation assumption matter?

[Erik Rigtorp](https://rigtorp.se/2013/06/08/estimating-order-queue-position.html)
describes why the location of a cancellation matters. Hide other orders'
IDs and maintain two estimates of shares ahead. The optimistic estimate
subtracts every cancellation down to zero. The pessimistic one assigns
cancellations behind the order first, limited by actual remaining size.
Subtract visible executions at the price from both.

- On 150 AAPL and 51 GOOG orders, the optimistic estimate implied a fill
  before the tracked order actually traded, or before tracking ended.
- On 61 AAPL and 25 GOOG first fills, the pessimistic estimate still
  had enough shares ahead to absorb that execution.

Neither estimate creates a trade in the historical record.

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
100 shares ahead at entry were +0.714 versus −0.826 cents for AAPL
and −0.386 versus −0.657 cents for GOOG. Queue size, market conditions
and fill selection vary together. One day cannot establish causality.

## Reproduce

Use the [historical inputs](historical.md#reproduce) and the same
`m` and `b` paths. The depth check runs before any measurement.

```sh
python3 scripts/audit_fifo.py "$m" "$b"
python3 scripts/queue_study.py "$m" "$b"
```
