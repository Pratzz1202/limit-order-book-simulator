# Proposal 03: Exchange Microstructure Parity (Display Priority, Pro-Rata, Auction Collars & Halts)

> **Roadmap Stage:** Stage 3 — **QT Microstructure & Matching Parity** (pairs directly with Proposal 01 for the **ACM ICAIF** / *Quantitative Finance* backtest-distortion ablation; executes after PRs #1–#4 and Proposal 04).

## 1. Gap & Evidence in Current Codebase
- `docs/queues.md:26-39` documented **30 visible executions** in AAPL (`25`) and GOOG (`5`) where an older identified order remained at the same displayed price, explicitly noting Nasdaq filing `34-67024` (orders whose ranked price/priority differs from displayed state). Yet `OrderBook` (`include/domain/orderbook.h`, `src/domain/orderbook.cpp`) models only strict `Price > Time` with displayed orders and single-order iceberg reserves:
  - No `HIDDEN` (non-displayed) order type, no `POST_ONLY` / price-to-comply modifier, and no `MIDPOINT_PEG` hidden matching inside the spread (`OrderBook::computePegPrice` clamps pegged orders strictly onto displayed prices and matches them at equal priority with non-pegged displayed liquidity).
  - No alternative allocation rules such as Pro-Rata or Split FIFO/Pro-Rata (`docs/research.md:9` defers these as outside the model).
- Call auctions (`OrderBook::indicativeAuction` and `runAuction`, `src/domain/orderbook.cpp:802-922`):
  - Reject all `MARKET` orders (`RejectReason::INVALID_AUCTION`, `L516`), preventing Market-On-Open (`MOO`), Market-On-Close (`MOC`), and Imbalance-Only (`IO`) auction liquidity.
  - Hardcode a single tie-break rule (highest price, `L815`), emit no indicative imbalance/clearing feed prior to uncross, and enforce no auction price collars or volatility extensions.
- Trading halts and LULD pauses (LOBSTER type `7`) are skipped as comments (`scripts/convert_lobster_to_engine.py:19-22`) because `EngineEvent` and `OrderBook` have no `HALT`/`RESUME` market-state machine.

## 2. Research & Exchange Specification Findings
1. **Nasdaq Equities Matching (`Rule 4757` / `Price-Display-Time`):**
   - At any price tier, priority is strictly `Price > Display Status > Time`: all displayed volume (and the displayed slice of reserve/iceberg orders) executes before *any* non-displayed (`HIDDEN`) volume at that price.
   - `Post-Only` (Add Liquidity Only) either rejects or slides by one tick if marketable on entry, preventing unintended taker fees while altering queue entry priority (`Rule 4757`, `34-67024`).
   - Non-displayed `MIDPOINT_PEG` orders rest at `(bestBid + bestAsk) / 2` (including half-tick midpoints) and match dark-to-dark or against incoming midpoint-crossing liquidity without altering displayed quotes.
2. **CME Globex Futures Matching (`Algorithm K` — Split FIFO / Pro-Rata):**
   - Rather than pure FIFO (which induces latency arms races; Budish et al., 2015), rate/STIR futures apply configurable hybrid matching:
     - Optional **TOP** (first improving order) and **LMM** (Lead Market Maker) percentage passes,
     - Splitting remaining aggressor quantity $Q_{\text{rem}}$ into $Q_{\text{FIFO}} = \lfloor P_{\text{FIFO}} Q_{\text{rem}} \rfloor$ (allocated by time priority) and $Q_{\text{PR}} = Q_{\text{rem}} - Q_{\text{FIFO}}$ (allocated proportionally as $\lfloor Q_{\text{PR}} \cdot q_i / \sum_j q_j \rfloor$ subject to a minimum allocation threshold),
     - Deterministic **FIFO fallback sweep** for fractional truncation remainders.
3. **Call Auction Pricing, Tie-Breaking & LULD Collars:**
   - Salek, Challet & Muni Toke (`arXiv:2301.05677`) specify Euronext's three-stage tie-breaker: (1) maximize executable volume $\to$ (2) minimize $|D(p) - S(p)|$ $\to$ (3) select $p$ closest to reference price (last trade / previous close). Comparing this directly against the current highest-price convention (`docs/auctions.md`) quantifies how venue tie-breaks affect clearing bias (`+0.0556` ticks on the 3-price grid in `tools/auction_study.cpp`).
   - **Nasdaq Rule 4754 (Closing Cross) & LULD (`Rule 4120`):** Real closing crosses require `MOC`/`LOC`/`IO` order classes (with `IO` re-pricing strictly to the NBBO/best side to offset net imbalances without crossing), periodic `AuctionImbalanceEvent` publication, and automated **price collars + extension windows** when the indicative uncross falls outside `[ref * (1 - collar), ref * (1 + collar)]` or leaves `MOO`/`MOC` market volume unexecuted.

## 3. Proposed Design

### A. Parameterized Allocation Policy (`MatchPolicy`)
Add `MatchPolicy` to `EngineConfig` (`include/app/engine.h`) and `OrderBook`:
- `PRICE_TIME` (default; preserves 100% parity with existing tests).
- `PRICE_DISPLAY_TIME`: split `LevelInfo` into `{displayedHead/Tail, hiddenHead/Tail}` (or store two intrusive chains per price level with `displayedQty` and `hiddenQty` updated in $O(1)$, reusing `OrderStore`). `match()` exhausts `displayedHead` before `hiddenHead`, and `CsvBookSink` publishes only `displayedQty`. Add `Order::displayMode` (`DISPLAYED`, `HIDDEN`, `ICEBERG`).
- `SPLIT_FIFO_PRO_RATA` (`fifoPct`, `proRataPct`, `minProRataLot`): execute FIFO slice first, distribute integer-floored pro-rata allocations across resting orders at `bestPrice`, and sweep remainder lots FIFO.

### B. Order Modifiers (`POST_ONLY`, `MIDPOINT_PEG` Dark Matching) & Market State (`HALT`/`RESUME`)
1. **`POST_ONLY` (`Reject` or `Slide`):** Checked in `OrderBook::addOrder` before `match()`; if marketable, either return `RejectReason::WOULD_TAKE_LIQUIDITY` or reprice one passive tick behind opposite best (`bestAsk - 1` / `bestBid + 1`).
2. **Half-tick `MIDPOINT_PEG` & Hidden Execution:** Allow `MIDPOINT_PEG` with `hidden = true` to rest on an un-displayed midpoint ledger (`bestBidPx_ + bestAskPx_` half-ticks, using `2 * tickScale_` grid or midpoint book) and match against incoming opposite `MIDPOINT_PEG` or aggressive limit orders crossing the midpoint, without polluting displayed quotes.
3. **`EventType::HALT` & `EventType::RESUME` (`BookState` enum: `CONTINUOUS`, `AUCTION`, `HALTED`):**
   - Reject continuous matching while `HALTED` (accepting cancels/auction-only orders per config).
   - Map LOBSTER message type `7` in `convert_lobster_to_engine.py` into `HALT`/`RESUME` instead of `# skipped message type 7`.

### C. Production Call Auction Specification
1. **Auction Order Classes:** Support `MOO`/`MOC` (market orders flagged valid inside `AUCTION` state, prioritized first in uncross) and `IO` (Imbalance-Only, valid only to offset net imbalance at the clearing price).
2. **Configurable `AuctionTieBreak`:** `HIGHEST_PRICE` (current), `LOWEST_PRICE`, `MIDPOINT_OF_TIED_RANGE`, and `CLOSEST_TO_REFERENCE` (Salek et al., `arXiv:2301.05677`), verified by extending `tests/test_auction.cpp`'s brute-force oracle (`4,096 + 1,000` random books).
3. **Collars, Extensions & Imbalance Feed:** Add `AuctionConfig { double collarPct; uint32_t maxExtensions; int64_t extensionNs; }` plus `BookEventSink::onAuctionImbalance(const AuctionImbalanceEvent&)`. If `indicativeAuction()` breaches the collar or leaves market imbalance unfilled, emit an extension event and widen the collar before clearing.

## 4. Redundancies Eliminated
- Consolidates `OrderBook::auctionMode_` boolean with an explicit `MarketState { CONTINUOUS, AUCTION, HALTED }` state machine.
- Merges `reserves_` side-map hidden accounting into per-level `hiddenHead`/`hiddenTail` + `hiddenQty` when `PRICE_DISPLAY_TIME` is unified cleanly, eliminating separate reserve hash-map lookups during `canFullyFill()` and `indicativeAuction()`.
- Eliminates the silent `# skipped message type 7` workaround in `scripts/convert_lobster_to_engine.py` once `HALT`/`RESUME` events exist.

## 5. Falsifiable Acceptance Criteria
1. **Exact backward compatibility:** Under `MatchPolicy::PRICE_TIME` and `AuctionTieBreak::HIGHEST_PRICE`, all existing CTest suites (`orderbook_tests`, `auction_reference`, `matching_reference`, `replay_parity`, `recovery`, `historical_depth`) must pass with zero behavioral drift.
2. **Reference oracle parity for new policies:** Extend `tests/test_auction.cpp` and `tests/test_matching.py` with independent brute-force Python/C++ reference models verifying:
   - `PRICE_DISPLAY_TIME`: 100% of displayed quantity executes before any hidden order at the same price, even when the hidden order arrived earlier; `QuoteEvent` never leaks hidden depth.
   - `SPLIT_FIFO_PRO_RATA`: Total filled quantity equals $\min(\text{incoming}, \text{levelQty})$ across 10,000 randomized tests with zero rounding leakage.
   - `CLOSEST_TO_REFERENCE` auction tie-break: eliminates the asymmetric `mean_offset_ticks = +0.0556` bias observed in `tools/auction_study.cpp` under `reflectBooks()`.
3. **Invariants under mixed state transitions:** `OrderBook::checkInvariants()` must pass after random sequences of `CONTINUOUS <-> HALTED <-> AUCTION` transitions, `POST_ONLY` rejections/slides, and `MOC`/`IO` uncrosses across all three book backends (`MAP`, `FLAT`, `LADDER`).
4. **Ablation integration (Proposal 01):** Quantify on multi-regime MBO data how enabling `PRICE_DISPLAY_TIME` (vs. strict `PRICE_TIME`) and `CLOSEST_TO_REFERENCE` auction tie-breaks alters passive queue fill rates and 1s/10s markouts relative to MBO ground truth.
