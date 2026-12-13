# Proposal 02: Multi-Level Queue-Reactive Hawkes Simulation, MLOFI & LOB-Bench Metrics

> **Roadmap Stage:** **Deferred / Optional — QR Track** (executes *after* PRs #1–#4, Proposal 04 [Stage 2], and Proposals 01 + 03 [Stage 3], since primary engineering/trading targets are **QD + QT** with **SWE** backup rather than generative ML / QR).

## 1. Gap & Evidence in Current Codebase
- `scripts/measure_flow.py` (`docs/historical.md:41-45`) computes only **Level-1 Order Flow Imbalance (OFI)** and reports negative out-of-sample predictive error reduction for lagged 10-second returns (`-0.33%` GOOG, `-0.02%` AAPL) while testing an OLS model with an intercept against a zero-change baseline.
- `scripts/quote_flow.py` (`docs/quote-flow.md`) generates **L1 best-quote changes only** from a memoryless morning transition pool conditioned on `(spread, bid_band, ask_band)`. Consequently:
  1. Updating execution odds (`--calibrate`) reduced execution-share MAE (`6.43 -> 4.82` pp AAPL, `6.88 -> 5.50` pp GOOG), yet degraded GOOG spread (`8.03 -> 8.48` cents), size (`43.29 -> 44.86` shares), and wait-time (`178.76 -> 182.90` ms) distributions (`docs/quote-flow.md:123-125`).
  2. Both frozen and updated generators missed the closing surge (`34.79% vs 18.42%` AAPL, `33.08% vs 16.68%` GOOG; `docs/quote-flow.md:96-97`) and `--calibrate` resets every afternoon block to `09:30:10` for 5,000 fixed steps (`scripts/quote_flow.py:259`).
  3. Scoring uses only three unconditional 1-D Wasserstein distances (`distance()` in `scripts/quote_flow.py:210-226`), omitting conditional dynamics and market-impact structure.

## 2. Research & Industry Findings
1. **Multi-Level OFI (MLOFI) & Cross-Asset Forecasting:**
   - Xu, Gould & Howison (`arXiv:1907.06230`) generalize L1 OFI (Cont, Kukanov & Stoikov, `arXiv:1011.6402`) to a vector $\text{MLOFI}_t = (\text{OFI}_t^{(1)}, \dots, \text{OFI}_t^{(K)})$ across levels $1 \dots K$ and show out-of-sample goodness-of-fit ($R^2$) improves monotonically with depth.
   - Cont, Cucuringu & Zhang (*Quantitative Finance* 2023, `arXiv:2112.13213`) show that compressing $\text{MLOFI}_t$ via PCA into a single **integrated OFI** captures contemporaneous price impact, while **lagged cross-asset OFIs** regularized via LASSO yield statistically significant out-of-sample short-horizon return predictability—addressing why univariate single-stock L1 OFI in `measure_flow.py` failed (`-0.33%` / `-0.02%`).
2. **Queue-Reactive Hawkes Models fix Markov memory & shape failures:**
   - Wu, Rambaldi, Muzy & Bacry (`arXiv:1901.08938`) combine Huang, Lehalle & Rosenbaum's Queue-Reactive Model (`arXiv:1312.0563`) with multivariate Hawkes excitation kernels:
     $$\lambda_e(t \mid \mathcal{F}_t) = \mu_e(Q_t) + \sum_{e'} \int_0^t \alpha_{e, e'} e^{-\beta_{e, e'}(t - s)} dN_{e'}(s)$$
   - Empirically on Eurex Bund and DAX, adding Hawkes excitation to queue-reactive base rates fixes both **inter-event time clustering** and **queue-size distribution shapes** while cleanly separating imbalance-driven market-order/mid-price intensities from limit/cancel dynamics.
   - Combining intraday time-of-day rate scaling $\lambda_{\text{TOD}}(t)$ (already measured in `scripts/session_rates.py` and `docs/sessions.md`) with queue-reactive Hawkes kernels resolves the stationary morning-rate failure that caused both `measure_flow.py` Poisson scores and `quote_flow.py` closing-hour shares to fail.
3. **Standardized Evaluation Beyond Unconditional Wasserstein (`LOB-Bench` & `LOB-Impact`):**
   - *LOB-Bench* (Nagy et al., ICML 2025, `arXiv:2502.09172`) proves that unconditional 1-D marginal checks miss temporal realism; generators must be evaluated on:
     - **Conditional distributions** (spread, queue volume, and imbalance conditioned on prior state/event),
     - **Order-flow sign autocorrelation** and **cross-correlation**,
     - **Price response functions** $R(\ell) = \langle (m_{t+\ell} - m_t)\epsilon_t \rangle$ (Bouchaud et al., 2018),
     - **Out-of-sample classifier / discriminator separability** (AUC/accuracy distinguishing real vs. synthetic sequences).
   - *LOB-Impact* (Nigmatulin et al., ICAIF 2026, `arXiv:2610.27100`) shows distributional fidelity alone does not verify counterfactual price response under metaorders; synthetic generators should additionally pass an injected-child-order impact & post-trade relaxation sanity check.

## 3. Proposed Design

### A. Fix `measure_flow.py` Baselines & Extend to MLOFI + Cross-Impact
1. **Baseline separation:** Report out-of-sample error reduction against **both** zero-change ($\sum w_t^2$) and **constant-drift** ($\sum (w_t - \bar{y}_{\text{train}})^2$) baselines so morning drift bias (`intercept_cents`) is separated from flow signal.
2. **MLOFI ($K = 1 \dots 10$):** Extend `Window::observe()` in `scripts/measure_flow.py` using the full 10-level LOBSTER snapshots already validated by `tools/lobster_depth.cpp` to compute $\text{MLOFI}^{(1..10)}$ and PCA-integrated OFI (`arXiv:2112.13213`).
3. **Cross-Impact Alignment:** Add multi-symbol aligned time-bin evaluation (`AAPL` $\leftrightarrow$ `GOOG`) using regularized lagged regression (Ridge/LASSO) on standardized time grids.

### B. Multi-Level Time-Rescaled Queue-Reactive Hawkes Generator (`scripts/qr_hawkes.py`)
1. **State representation:** Track depth levels $k \in \{1, \dots, K\}$ around the reference mid-price (`Huang et al. 2015`) instead of L1 `(spread, bid_band, ask_band)` only.
2. **Time-rescaled multiplicative baseline:**
   - Modulate morning base intensities $\mu_e(Q_t)$ by a smooth causal trailing intraday volume factor $\hat{\lambda}_{\text{TOD}}(t)$ (estimated strictly on trailing intervals or prior sessions, matching the no-lookahead contract of `session_rates.py` / `bx_rates.py`).
   - Add multi-exponential Hawkes excitation ($M \in \{1, 2\}$ kernels per event pair `{add_bid, add_ask, cancel_bid, cancel_ask, trade_bid, trade_ask}`) fit via log-likelihood on morning MBO timestamps (fast $O(1)$ recursive decay updates during Ogata thinning simulation).
3. **Fix `--calibrate` block initialization in `quote_flow.py`:** Seed each 30-minute block from the **actual observed quote state at block start** (`observed[0]`) and simulate over the block's **actual 30-minute horizon** rather than resetting to `09:30:10` for 5,000 events.
4. **C++ Engine Verification:** Emit generated event streams in compact CSV / human format and verify 100% acknowledgement/trade/depth parity through `orderbook_simulator` (retaining the verification discipline of `quote_flow.py:verify()`).

### C. `LOB-Bench` Evaluation Suite (`scripts/eval_lob_realism.py`)
Replace `quote_flow.py`'s ad-hoc 3-metric comparison with a unified evaluation module reporting:
1. Unconditional & conditional $L_1$ / Wasserstein-1 distances (`spread`, `L1..L5` depth, `OFI`, `inter-arrival time`).
2. Trade-sign autocorrelation decay $\text{ACF}(\epsilon_t, \ell)$ and price response function $R(\ell)$ over $\ell \in [1, 1000]$ events.
3. Lightweight linear/GBDT classifier AUC separating real held-out afternoon blocks from generated sequences (targeting movement toward `0.50`).

## 4. Redundancies Eliminated
- Consolidates duplicated rate-scoring and digest helpers shared across `scripts/measure_flow.py`, `scripts/bx_rates.py`, and `scripts/session_rates.py` into a single `scripts/market_metrics.py` helper module.
- Supersedes `quote_flow.py`'s heuristic L1 odds-multiplier (`factor = prior / morning`) once the time-rescaled Queue-Reactive Hawkes generator passes all parity and `LOB-Bench` checks.

## 5. Falsifiable Acceptance Criteria
1. **Multi-regime MBO dataset bar (required for publication claims):** All MLOFI, Queue-Reactive Hawkes, and `LOB-Bench` evaluations must validate across **multi-month, multi-stock modern MBO data** (spanning small-tick and large-tick regimes and multiple volatility dates), not solely June 21, 2012 AAPL/GOOG.
2. **MLOFI vs L1 OFI:** Contemporaneous out-of-sample $R^2$ using $K=10$ MLOFI / integrated OFI must strictly exceed the L1 OFI scores (`48.10%` AAPL, `27.91%` GOOG on the baseline sample and consistently across modern tickers).
3. **Distributional & Temporal Improvement over `quote_flow.py`:** On held-out afternoon blocks (`13:00–15:59:50`), the time-rescaled Queue-Reactive Hawkes model must simultaneously reduce:
   - Spread, size, and inter-arrival Wasserstein-1 distances relative to `quote_flow.py`'s morning Markov baseline (`4.07` cents / `23.54` shares / `17.39` ms AAPL; `8.15` cents / `35.29` shares / `62.74` ms GOOG),
   - Closing-block (`15:30–15:59:50`) execution-share error (from `16.4` pp gap down cleanly),
   - Trade-sign autocorrelation $L_1$ error over lags $1\dots 100$.
4. **Engine Replay Parity:** 100% of generated messages must execute through `orderbook_simulator --check-invariants-every 1000` with zero rejections and zero depth/trade mismatches.
