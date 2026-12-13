# Proposal 01: Latency-Aware Closed-Loop Replay & Empirical Queue Calibration

> **Roadmap Stage:** Stage 3 — **QT + Full-Stack QD** (ACM ICAIF / Microstructure Research Track; executes after PRs #1–#4 and Proposal 04, paired with Proposal 03).

## 1. Gap & Evidence in Current Codebase
- `MatchingEngine` (`include/app/engine.h`), `tools/lobster_depth.cpp`, and `scripts/quote_flow.py` operate strictly as **open-loop event replayers**: messages execute sequentially at their feed timestamps with zero simulated network latency, zero trading agent loop, and zero counterfactual market response (`docs/research.md:83-85`).
- `scripts/queue_study.py` tracks **8,482 AAPL and 4,097 GOOG named joins** (`results/aapl-queue.json`, `results/goog-queue.json`) against deterministic `optimistic` (`150` AAPL / `51` GOOG premature errors) and `pessimistic` (`61` AAPL / `25` GOOG missed fills) queue-ahead bounds (`docs/queues.md:67-81`), without calibrating or evaluating any probabilistic cancellation estimator against the named MBO ground truth.
- Single-thread and sharded runners share no discrete-event virtual clock decoupling feed observation delay from order-entry delay.

## 2. Research & Industry Findings
1. **Zero-latency replay invalidates execution backtests:**
   - Budish, Cramton & Shim (*QJE*, 2015) and Wah & Wellman (2013) show that continuous limit order books convert microscopic reaction speed into mechanical sniping rents whenever public information or quote updates propagate asynchronously.
   - ABIDES (Byrd et al., `arXiv:1904.12066`) and MAXE (Belcak et al., 2021) isolate this via a discrete-event min-heap kernel that separates **matching-engine clock**, **feed delivery latency ($\delta_{\text{feed}}$)**, and **order submission latency ($\delta_{\text{order}}$)**.
   - `hftbacktest` (`IntpOrderLatency`) demonstrates that flat constant delays understate tail adverse selection during burst congestion; order entry latency must interpolate empirical or queue-load-dependent delay curves.
2. **Uniform and proportional L2 queue estimators are empirically misspecified:**
   - Moallemi & Yuan (2016, `SSRN 2996221`) decompose resting order value into static half-spread minus adverse selection plus dynamic queue-advancement optionality; cancellations ahead of an order alter both fill probability and adverse selection conditioning.
   - Gu et al. (`arXiv:1112.6085`) establish empirically that cancellation intensity is non-uniform along a price level—spiking near the **front of the queue** and flattening toward the **back**—directly contradicting proportional-cancellation heuristics (Rigtorp, 2013).
   - `hftbacktest` (`PowerProbQueueModel`, `LogProbQueueModel`) models advancement probability on Level-2 depth decreases as $p = \frac{f(\text{back})}{f(\text{back}) + f(\text{front})}$ with $f(x) = x^n$ or $f(x) = \ln(1 + x)$, while particle-filter estimators (e.g., *VertoxQuant*) preserve full discrete position uncertainty rather than collapsing to a single biased point estimate.
3. **Counterfactual market impact cannot be learned from next-token realism alone:**
   - Bouchaud, Bonart, Donier & Gould (*Trades, Quotes and Prices*, 2018) establish that trade signs induce persistent transient impact via a decaying response kernel $R(\ell) = \langle (p_{t+\ell} - p_t) \cdot \epsilon_t \rangle$.
   - *LOB-Impact* (Nigmatulin et al., `arXiv:2610.27100`, ACM ICAIF 2026) proves that even generative LOB models scoring well on distributional metrics (`LOB-Bench`, `arXiv:2502.09172`) fail counterfactual execution tests: their metaorder impact exponents overshoot ($\delta \in [0.63, 1.21]$ vs. empirical square-root $\approx 0.5$) and fail to relax after execution stops. Therefore, historical tape perturbation requires explicit transient replenishment rather than assuming static downstream tape messages.

## 3. Proposed Design

### A. Discrete-Event Simulation Kernel (`sim/` Layer)
Extend the layering contract in `scripts/check_layering.py` cleanly as:
```text
domain <- feed, io <- app <- sim <- runtime
```
- **`SimClock` & `EventScheduler` (`include/sim/scheduler.h`):** Min-heap priority queue ordered by `(deliveryTimeNs, seqTieBreak)` where `deliveryTimeNs` uses `int64_t` nanoseconds since midnight (`feed_time.py` / `a7106da` parity).
- **Asymmetric Latency Channels:**
  - Historical tape messages enter the `MatchingEngine` directly at feed timestamp $t_{\text{exch}}$.
  - `BookEventSink` snapshots / trade notifications arrive at `StrategyAgent::onMarketData(ev, t_rx)` at $t_{\text{rx}} = t_{\text{exch}} + \delta_{\text{feed}}(t_{\text{exch}})$.
  - Agent actions emitted at $t_{\text{rx}}$ arrive at `MatchingEngine::processEvent` at $t_{\text{arr}} = t_{\text{rx}} + \delta_{\text{order}}(\lambda_t)$, where $\delta_{\text{order}}$ supports constant, empirical distribution, or message-rate-interpolated (`IntpOrderLatency`) curves.
- **Agent Order Namespace Isolation:** Partition simulated agent order IDs into a reserved high/negative range or separate ID offset (preventing collisions with historical tape IDs in `OrderBook::idIndex_`) and tag `Order::owner = "SIM_AGENT"` so `TradeEvent` separates agent fills from historical tape trades cleanly.
- **Python Strategy Interface (`nanobind` / `pybind11`):** Expose thin bindings over `SimClock` / `EventScheduler` / `MatchingEngine` (enabled via `-DORDERBOOK_BUILD_PYTHON=ON`) so rapid QT/QD strategy prototyping and queue-model experiments run in Python without touching the C++ hot path.

### B. Empirical Calibration of L2 Queue-Position Models (`scripts/queue_study.py`)
Leverage the existing `8,482` AAPL and `4,097` GOOG named-order joins in `scripts/queue_study.py` (which currently only count deterministic `optimistic` vs `pessimistic` misses) to benchmark L2 queue estimators directly against MBO ground truth:
1. Implement side-by-side estimators updated strictly from Level-2 aggregate deltas (`prev_qty`, `new_qty`, `exec_qty`):
   - Deterministic bounds (`optimistic`, `pessimistic`, existing baseline).
   - Proportional (`f(x) = x`), Power (`f(x) = x^n`, sweeping $n \in \{0.5, 1, 2, 3\}$), and Log (`f(x) = ln(1 + x)`).
   - Discrete 1-D Queue-Position Particle Filter ($M$ particles over $[0, Q_t]$ with front-weighted vs uniform cancellation hazard).
2. Remove the one-order-per-side tracking bottleneck in `scripts/queue_study.py:93` by tracking **all** eligible best-price joins per price/side in a map keyed by `order_id`, eliminating the short-wait selection bias noted in `docs/queues.md:63-65`.

### C. Counterfactual Perturbation Modes for Historical Replay
Provide two explicit replay modes when simulated agent orders interact with a historical MBO tape:
1. **Non-reactive bounded tape (control):** Agent liquidity consumes or rests alongside historical tape; if a historical `CANCEL`/`MODIFY` targets an order already filled by the simulated agent, log and reconcile (`EXPIRED_BY_SIM_FILL`) rather than aborting, and account for displaced historical aggressor volume.
2. **Transient-impact / propagator adjustment:** When simulated aggressive fills deplete historical resting volume by $\Delta Q$, inject a bounded liquidity-replenishment intensity proportional to $R(\ell)$ decay (and suppress stale downstream tape cancels on depleted levels) to model temporary spread/depth recovery rather than permanent holes.

## 4. Redundancies Eliminated
- Replaces ad-hoc `optimistic`/`pessimistic` binary failure counters in `scripts/queue_study.py` with a unified estimator interface scored on ground-truth MBO joins.
- Eliminates one-per-side active tracking bias in `scripts/queue_study.py:93`.
- Reuses `OrderBook` + `BookEventSink` directly inside `sim/` instead of building a parallel Python matching model.

## 5. Falsifiable Acceptance Criteria
1. **Multi-regime dataset bar (required for publication claims):** All empirical queue-calibration and strategy-ablation tables must evaluate across **multi-month, multi-stock modern MBO data** (e.g., 20+ tickers spanning small-tick and large-tick regimes and high-/low-volatility sessions via ITCH/Databento/modern LOBSTER)—not solely the 1-day June 21, 2012 AAPL/GOOG pair.
2. **Passive market-making adverse-selection ablation (QT benchmark):** Run an inventory-skewed passive market-making benchmark across three simulator fidelity tiers (`0` latency + naive L2 $\to$ asymmetric `(feedDelayNs, orderDelayNs)` $\to$ calibrated L2 queue / MBO ground truth + Proposal 03 `Price-Display-Time`) and measure how each simplification shifts fill rate, 1s/10s markout, and realized PnL. Increasing $\delta_{\text{feed}} + \delta_{\text{order}}$ from `0` to `20–100 µs` must strictly degrade markout-adjusted PnL (falsifying zero-latency sniping artifacts).
3. **Queue estimator out-of-sample calibration:** On held-out MBO joins (starting with the existing `8,482` AAPL + `4,097` GOOG pairs and scaling to the multi-regime set), at least one calibrated probabilistic model (`PowerProbQueueModel` or particle filter) must achieve lower Brier score on `fill_before_cancel_or_price_leave` and lower MAE on fill timestamp than both deterministic `optimistic`/`pessimistic` bounds and `n=1` proportional.
4. **Multi-order tracking parity:** Removing the one-order-per-side lock in `queue_study.py` must reproduce identical conflict IDs to `audit_fifo.py` (`25` AAPL, `5` GOOG) while increasing tracked sample coverage without altering deterministic FIFO violation logic.
5. **Determinism:** Given fixed `(tape, seed, latency_config)`, two `sim` runs (C++ or Python binding) must produce byte-identical `events.csv`, `trades.csv`, and agent fill logs.
