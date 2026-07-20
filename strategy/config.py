"""Configuration dataclasses for the strategy layer.

Every numeric knob referenced by the Avellaneda-Stoikov model or the
adverse-selection filter lives here (never hardcoded in the strategy logic
itself), and both dataclasses round-trip through `dataclasses.asdict` so a
backtest run's exact parameters can be dumped alongside its report for
reproducibility.
"""

from __future__ import annotations

from dataclasses import dataclass


@dataclass
class AvellanedaStoikovConfig:
    # --- Avellaneda & Stoikov (2008) model parameters ---
    gamma: float = 0.1          # risk aversion
    kappa: float = 100.0        # order arrival intensity decay (see README: calibrated offline, exposed here)
    sigma_window_updates: int = 200   # book updates used for the rolling realized-vol estimate of sigma
    sigma_fallback: float = 0.5  # dollars: used until sigma_window_updates samples accumulate each day
    # T horizon: should match the *actual* wall-clock span of one generated
    # day file, not a literal trading session length -- the synthetic
    # generator's timestamps are compressed (a "day" is however long it
    # takes to emit `messages_per_day` events at `rate_hz`, typically well
    # under a real 6.5h session; see README "Data"). Check the real span
    # with a quick replay if you change the dataset's message rate/count.
    trading_day_seconds: float = 70.0

    # --- inventory / sizing ---
    inventory_limit: int = 500   # max |inventory| in shares; strategy stops quoting the side that would breach it
    order_qty: int = 100         # shares per quote

    # --- operational ---
    quote_refresh_seconds: float = 0.5  # minimum time between requotes (avoids requoting on every tick)
    tick_size: float = 0.01

    # --- adverse-selection filter toggle (the strategy itself is filter-agnostic;
    # the backtester constructs two strategy instances, one with and one without,
    # for the required before/after comparison) ---
    use_adverse_selection_filter: bool = False


@dataclass
class AdverseSelectionFilterConfig:
    # rolling window (in trade prints) used for both signals below.
    # Calibrated empirically against a 60-day backtest (see README
    # "Strategy" -- "Adverse-selection filter calibration") for the best
    # tradeoff found between toxic-fill reduction and not rejecting so many
    # candidate fills that the strategy stops quoting in practice.
    window_trades: int = 30

    # signal 1: order-flow imbalance over the window, in [-1, 1].
    # +1 = every trade in the window was a buy-aggressor (resting sell hit),
    # -1 = every trade was a sell-aggressor (resting buy hit).
    imbalance_threshold: float = 0.3

    # signal 2: short-term momentum = (last trade price - price `window_trades`
    # trades ago), expressed in ticks.
    momentum_threshold_ticks: float = 2.5

    # signal 3: "quote skew widening after a fill" proxy -- consecutive fills
    # on the same side (this strategy's own recent fills, not the market
    # tape) at/beyond this streak length flags subsequent same-side fills
    # as toxic too, modeling a market maker that's being run over. Empirically
    # this signal (not imbalance/momentum) drives most of the measured
    # reduction -- see README "Strategy".
    consecutive_same_side_streak: int = 4
