"""Backtest performance/risk metrics.

All functions here operate on the recorded output of an
`AvellanedaStoikovStrategy` run (its `mid_history`, `fills`, and quote
counters) -- see strategy/avellaneda_stoikov.py for what each field means
and why timestamps are a synthetic monotonic "global" clock rather than the
raw per-day message timestamp.
"""

from __future__ import annotations

import bisect
from dataclasses import dataclass, field

import numpy as np
import pandas as pd

TRADING_DAYS_PER_YEAR = 252  # annualization factor; documented assumption, not derived from the data
RISK_FREE_RATE = 0.0  # assumed zero: this is a market-making PnL series, not a benchmark-relative return


def build_equity_curve(mid_history: list[tuple[int, float]],
                        fills: list[tuple[int, int, float, int, int, float]]) -> pd.DataFrame:
    """Continuous mark-to-market equity curve sampled at every recorded mid update.

    equity(t) = cash_as_of(t) + inventory_as_of(t) * mid(t), where
    cash/inventory "as of t" are carried forward from the most recent fill
    at or before t (0/0 before the first fill).
    """
    mid_df = pd.DataFrame(mid_history, columns=["ts", "mid"]).sort_values("ts")
    mid_df["ts"] = mid_df["ts"].astype("int64")
    fills_df = pd.DataFrame(fills, columns=["ts", "side", "price", "qty", "inventory", "cash", "flagged"]).sort_values("ts")
    fills_df["ts"] = fills_df["ts"].astype("int64")
    fills_df["inventory"] = fills_df["inventory"].astype("float64")
    fills_df["cash"] = fills_df["cash"].astype("float64")

    merged = pd.merge_asof(mid_df, fills_df[["ts", "inventory", "cash"]], on="ts", direction="backward")
    merged["inventory"] = merged["inventory"].fillna(0)
    merged["cash"] = merged["cash"].fillna(0.0)
    merged["equity"] = merged["cash"] + merged["inventory"] * merged["mid"]
    return merged


def daily_pnl_series(equity_curve: pd.DataFrame, day_span_ns: int) -> pd.Series:
    """Last equity value per day-bucket -> day-over-day PnL (used for Sharpe)."""
    bucket = equity_curve["ts"] // day_span_ns
    daily_equity = equity_curve.groupby(bucket)["equity"].last()
    return daily_equity.diff().fillna(daily_equity.iloc[0] if len(daily_equity) else 0.0)


def sharpe_ratio(daily_pnl: pd.Series) -> float:
    """Annualized Sharpe on daily PnL. Risk-free rate assumed 0 (see module docstring)."""
    if len(daily_pnl) < 2 or daily_pnl.std(ddof=1) == 0:
        return 0.0
    return float((daily_pnl.mean() - RISK_FREE_RATE) / daily_pnl.std(ddof=1) * np.sqrt(TRADING_DAYS_PER_YEAR))


def max_drawdown(equity_curve: pd.DataFrame) -> dict:
    equity = equity_curve["equity"]
    running_max = equity.cummax()
    drawdown = equity - running_max
    idx = drawdown.idxmin()
    dollars = float(drawdown.min()) if len(drawdown) else 0.0
    peak_at_trough = float(running_max.loc[idx]) if len(drawdown) else 0.0
    pct = (dollars / peak_at_trough) if peak_at_trough > 1e-9 else float("nan")
    return {"max_drawdown_dollars": dollars, "max_drawdown_pct_of_peak": pct}


def fill_and_quote_metrics(strategy) -> dict:
    total_quotes = strategy.bid_quotes_sent + strategy.ask_quotes_sent
    total_filled_quotes = strategy.bid_quotes_filled + strategy.ask_quotes_filled
    n_fills = len(strategy.fills)
    return {
        "quotes_sent": total_quotes,
        "quotes_filled": total_filled_quotes,
        "fill_ratio": (total_filled_quotes / total_quotes) if total_quotes else 0.0,
        "fill_events": n_fills,
        "quote_to_trade_ratio": (total_quotes / n_fills) if n_fills else float("inf"),
    }


def _ex_post_toxic_flags(fills: list[tuple], mid_history: list[tuple[int, float]],
                          horizon_seconds: float, threshold_ticks: float, tick_size: float) -> list[bool]:
    if not fills:
        return []
    mid_sorted = sorted(mid_history, key=lambda p: p[0])
    ts_arr = [p[0] for p in mid_sorted]
    mid_arr = [p[1] for p in mid_sorted]
    horizon_ns = int(horizon_seconds * 1e9)
    threshold = threshold_ticks * tick_size

    flags = []
    for row in fills:
        ts, side, price = row[0], row[1], row[2]
        target = ts + horizon_ns
        idx = bisect.bisect_left(ts_arr, target)
        idx = min(idx, len(mid_arr) - 1)
        later_mid = mid_arr[idx]
        if side == 0:  # Side.Buy: we bought, adverse if price fell
            flags.append(later_mid < price - threshold)
        else:  # Side.Sell: we sold, adverse if price rose
            flags.append(later_mid > price + threshold)
    return flags


def toxic_fill_rate(fills: list[tuple],
                     mid_history: list[tuple[int, float]],
                     horizon_seconds: float = 5.0,
                     threshold_ticks: float = 2.0,
                     tick_size: float = 0.01) -> dict:
    """Ex-post ("markout") toxic-fill rate: a fill is toxic if the mid price
    `horizon_seconds` later has moved against the side we transacted on by
    more than `threshold_ticks`. This is an ex-post label computed with the
    benefit of hindsight over the full tape -- it is intentionally *not* the
    same real-time heuristic the adverse-selection filter uses to decide
    whether to accept a fill (see strategy/adverse_selection_filter.py),
    which only sees backward-looking signals. Comparing this ex-post rate
    between a filtered and unfiltered run is what substantiates the
    "reduces toxic fills by roughly a third" claim.
    """
    if not fills:
        return {"toxic_fills": 0, "total_fills": 0, "toxic_fill_rate": 0.0}
    flags = _ex_post_toxic_flags(fills, mid_history, horizon_seconds, threshold_ticks, tick_size)
    toxic = sum(flags)
    return {
        "toxic_fills": toxic,
        "total_fills": len(fills),
        "toxic_fill_rate": toxic / len(fills),
    }


def filter_precision_recall(fills: list[tuple], mid_history: list[tuple[int, float]],
                             horizon_seconds: float = 5.0, threshold_ticks: float = 2.0,
                             tick_size: float = 0.01) -> dict:
    """Unbiased evaluation of the real-time classifier against the ex-post
    label. Meaningful on a run where `flagged` did NOT affect which fills
    were realized (i.e. the baseline/unfiltered run) -- on the filtered run,
    every realized fill has `flagged == False` by construction, since a
    True would have been rejected before becoming a fill.
    """
    if not fills:
        return {"precision": float("nan"), "recall": float("nan"), "n_flagged": 0, "n_toxic": 0}
    ex_post = _ex_post_toxic_flags(fills, mid_history, horizon_seconds, threshold_ticks, tick_size)
    flagged = [row[6] for row in fills]
    tp = sum(1 for f, t in zip(flagged, ex_post) if f and t)
    fp = sum(1 for f, t in zip(flagged, ex_post) if f and not t)
    fn = sum(1 for f, t in zip(flagged, ex_post) if not f and t)
    n_flagged = sum(flagged)
    n_toxic = sum(ex_post)
    return {
        "precision": tp / n_flagged if n_flagged else float("nan"),
        "recall": tp / n_toxic if n_toxic else float("nan"),
        "n_flagged": n_flagged,
        "n_toxic": n_toxic,
    }


@dataclass
class BacktestResult:
    label: str
    equity_curve: pd.DataFrame
    daily_pnl: pd.Series
    sharpe: float
    drawdown: dict
    fill_metrics: dict
    toxicity: dict
    final_inventory: int
    final_pnl: float
    rejected_toxic_count: int = 0
    extra: dict = field(default_factory=dict)


def summarize(strategy, label: str, day_span_ns: int, markout_horizon_seconds: float,
              markout_threshold_ticks: float, tick_size: float) -> BacktestResult:
    equity_curve = build_equity_curve(strategy.mid_history, strategy.fills)
    daily_pnl = daily_pnl_series(equity_curve, day_span_ns)
    sharpe = sharpe_ratio(daily_pnl)
    dd = max_drawdown(equity_curve)
    fq = fill_and_quote_metrics(strategy)
    tox = toxic_fill_rate(strategy.fills, strategy.mid_history, markout_horizon_seconds,
                           markout_threshold_ticks, tick_size)
    prec_recall = filter_precision_recall(strategy.fills, strategy.mid_history, markout_horizon_seconds,
                                           markout_threshold_ticks, tick_size)
    final_equity = float(equity_curve["equity"].iloc[-1]) if len(equity_curve) else 0.0
    return BacktestResult(
        label=label,
        equity_curve=equity_curve,
        daily_pnl=daily_pnl,
        sharpe=sharpe,
        drawdown=dd,
        fill_metrics=fq,
        toxicity=tox,
        final_inventory=strategy.inventory,
        final_pnl=final_equity,
        rejected_toxic_count=strategy.rejected_toxic_count,
        extra={"precision_recall": prec_recall},
    )
