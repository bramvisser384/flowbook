"""Inventory-aware market making strategy (Avellaneda & Stoikov, 2008).

Reference: M. Avellaneda & S. Stoikov, "High-frequency trading in a limit
order book", Quantitative Finance, 8(3), 2008.

    reservation price:  r(s, q, t) = s - q * gamma * sigma^2 * tau
    optimal half-spread: delta      = gamma * sigma^2 * tau + (2/gamma) * ln(1 + gamma/kappa)
    quotes: bid = r - delta/2, ask = r + delta/2

where `s` is the mid price, `q` the current signed inventory, `tau` the
fraction of the trading day remaining (1.0 at the open, 0.0 at the close),
`sigma` a realized-volatility estimate expressed as a full-trading-day
standard deviation (dollars), `gamma` risk aversion, and `kappa` the
order-arrival-intensity decay parameter (see strategy/config.py).

Fill simulation (the engine replays *historical* messages only; it has no
live order-entry path for a strategy's own orders): a resting quote is
considered filled when the historical tape prints a trade at or through its
price -- i.e. our bid fills when a resting-buy-hit trade prints at or below
our bid price, our ask fills when a resting-sell-hit trade prints at or
above our ask price, capped at our quote's remaining size. This is a
standard, documented simplification for backtesting passive quoting
strategies (sometimes called "touch" or "sweep-to-price" fill simulation).
It does not model queue position, so it is optimistic about fill
probability at a shared price level -- see README "Strategy" for the
limitation and why it doesn't affect the adverse-selection before/after
comparison (both arms use the same fill model).
"""

from __future__ import annotations

import math
from collections import deque

from lob_engine import Side, Trader

from strategy.adverse_selection_filter import AdverseSelectionFilter
from strategy.config import AdverseSelectionFilterConfig, AvellanedaStoikovConfig


def _round_to_tick(price: float, tick: float) -> float:
    return round(price / tick) * tick


class AvellanedaStoikovStrategy(Trader):
    # Message timestamps are nanoseconds since each *day's* session start (see
    # engine/include/lob/messages.hpp) and reset to ~0 for every new day file.
    # For a continuous 60-day equity curve/markout analysis we need a single
    # monotonically increasing clock, so recorded events use
    # `day_index * GLOBAL_DAY_SPAN_NS + local_ts` instead of the raw local ts.
    # GLOBAL_DAY_SPAN_NS just needs to safely exceed any single day's local ts
    # range (including burst overrun past the nominal session length).
    GLOBAL_DAY_SPAN_NS = 24 * 3600 * 10 ** 9

    def __init__(self, config: AvellanedaStoikovConfig,
                 filter_config: AdverseSelectionFilterConfig | None = None):
        super().__init__()
        self.config = config
        self._filter = AdverseSelectionFilter(filter_config or AdverseSelectionFilterConfig(), config.tick_size)

        # inventory / pnl
        self.inventory = 0
        self.cash = 0.0

        # rolling state for sigma estimation: (ts_seconds, mid_dollars)
        self._mid_window: deque[tuple[float, float]] = deque(maxlen=config.sigma_window_updates)
        self._last_mid: float | None = None

        # active quotes
        self.bid_price: float | None = None
        self.ask_price: float | None = None
        self.bid_qty_remaining = 0
        self.ask_qty_remaining = 0
        self._bid_ever_filled = False
        self._ask_ever_filled = False
        self._last_quote_ts_ns: int | None = None
        self._day_start_ts_ns: int | None = None
        self._day_index = 0

        # research/metrics output (see backtest/metrics.py for analysis)
        self.mid_history: list[tuple[int, float]] = []  # (ts_ns, mid) deduped on change
        self.fills: list[tuple[int, int, float, int, int, float]] = []  # ts_ns, side, price, qty, inventory_after, cash_after
        self.quotes_log: list[tuple[int, int, float]] = []  # ts_ns, side, price -- one row per (re)posted quote
        self.rejected_toxic_count = 0

        self.bid_quotes_sent = 0
        self.bid_quotes_filled = 0
        self.ask_quotes_sent = 0
        self.ask_quotes_filled = 0

    # ------------------------------------------------------------------
    # Day/session management
    # ------------------------------------------------------------------
    def start_new_day(self, day_index: int) -> None:
        """Reset the T-t horizon clock for a new trading day.

        Inventory, cash, and the rolling metrics logs persist across days
        (a 60-day backtest is one continuous book of PnL); only the
        intraday quoting clock and open quotes reset. `day_index` (0, 1, 2, ...)
        is used only to build a monotonic global timestamp for recorded
        events -- see GLOBAL_DAY_SPAN_NS.
        """
        self._day_index = day_index
        self._day_start_ts_ns = None
        self._last_quote_ts_ns = None
        self._mid_window.clear()  # local ts resets each day; a stale window would corrupt the sigma estimate
        self._tally_and_clear_quote(Side.Buy)
        self._tally_and_clear_quote(Side.Sell)

    def _global_ts(self, local_ts: int) -> int:
        return self._day_index * self.GLOBAL_DAY_SPAN_NS + local_ts

    # ------------------------------------------------------------------
    # Trader callbacks
    # ------------------------------------------------------------------
    def on_book_update(self, symbol, book, ts) -> None:
        bid = book.best_bid()
        ask = book.best_ask()
        if bid is None or ask is None:
            return
        mid = (bid[0] + ask[0]) / 2.0 / 10000.0
        if mid != self._last_mid:
            self._last_mid = mid
            self.mid_history.append((self._global_ts(ts), mid))
            self._mid_window.append((ts / 1e9, mid))

        if self._day_start_ts_ns is None:
            self._day_start_ts_ns = ts
        if self._last_quote_ts_ns is None or \
                (ts - self._last_quote_ts_ns) / 1e9 >= self.config.quote_refresh_seconds:
            self._requote(ts, mid)

    def on_trade(self, symbol, side, price, qty, ts) -> None:
        price_dollars = price / 10000.0
        self._filter.observe_trade(side, price_dollars)

        if side == Side.Buy and self.bid_price is not None and self.bid_qty_remaining > 0 \
                and price_dollars <= self.bid_price:
            self._try_fill(Side.Buy, price_dollars, min(qty, self.bid_qty_remaining), ts)
        elif side == Side.Sell and self.ask_price is not None and self.ask_qty_remaining > 0 \
                and price_dollars >= self.ask_price:
            self._try_fill(Side.Sell, price_dollars, min(qty, self.ask_qty_remaining), ts)

    # ------------------------------------------------------------------
    # Internals
    # ------------------------------------------------------------------
    def _try_fill(self, side: Side, price: float, qty: int, ts: int) -> None:
        # Always evaluate the classifier (even when not enforced) so the
        # baseline run's realized fills carry an unbiased "would this have
        # been flagged toxic" label for the report's precision/recall
        # diagnostic -- see backtest/metrics.py `filter_precision_recall`.
        flagged = self._filter.is_toxic(int(side))

        if self.config.use_adverse_selection_filter and flagged:
            self.rejected_toxic_count += 1
            # a real market maker detecting toxic flow would pull the quote,
            # not just skip this one touch -- withdraw it until the next requote.
            if side == Side.Buy:
                self.bid_qty_remaining = 0
            else:
                self.ask_qty_remaining = 0
            return

        if side == Side.Buy:
            self.inventory += qty
            self.cash -= price * qty
            self.bid_qty_remaining -= qty
            self._bid_ever_filled = True
        else:
            self.inventory -= qty
            self.cash += price * qty
            self.ask_qty_remaining -= qty
            self._ask_ever_filled = True

        self._filter.observe_fill(int(side))
        self.fills.append((self._global_ts(ts), int(side), price, qty, self.inventory, self.cash, flagged))

    def _sigma_estimate(self) -> float:
        if len(self._mid_window) < 10:
            return self.config.sigma_fallback
        ts = [p[0] for p in self._mid_window]
        mids = [p[1] for p in self._mid_window]
        returns = [mids[i] - mids[i - 1] for i in range(1, len(mids))]
        dts = [ts[i] - ts[i - 1] for i in range(1, len(ts))]
        mean_dt = sum(dts) / len(dts)
        if mean_dt <= 0:
            return 0.02
        mean_ret = sum(returns) / len(returns)
        var_ret = sum((r - mean_ret) ** 2 for r in returns) / max(1, len(returns) - 1)
        var_rate_per_sec = var_ret / mean_dt
        sigma_day = math.sqrt(max(var_rate_per_sec, 0.0) * self.config.trading_day_seconds)
        return max(sigma_day, 1e-6)

    def _tally_and_clear_quote(self, side: Side) -> None:
        if side == Side.Buy and self.bid_price is not None:
            self.bid_quotes_sent += 1
            if self._bid_ever_filled:
                self.bid_quotes_filled += 1
            self.bid_price = None
            self.bid_qty_remaining = 0
            self._bid_ever_filled = False
        elif side == Side.Sell and self.ask_price is not None:
            self.ask_quotes_sent += 1
            if self._ask_ever_filled:
                self.ask_quotes_filled += 1
            self.ask_price = None
            self.ask_qty_remaining = 0
            self._ask_ever_filled = False

    def _requote(self, ts: int, mid: float) -> None:
        self._tally_and_clear_quote(Side.Buy)
        self._tally_and_clear_quote(Side.Sell)

        cfg = self.config
        elapsed = (ts - self._day_start_ts_ns) / 1e9
        tau = max(1e-6, min(1.0, (cfg.trading_day_seconds - elapsed) / cfg.trading_day_seconds))
        sigma = self._sigma_estimate()

        reservation = mid - self.inventory * cfg.gamma * sigma ** 2 * tau
        spread = cfg.gamma * sigma ** 2 * tau + (2.0 / cfg.gamma) * math.log(1.0 + cfg.gamma / cfg.kappa)
        half = spread / 2.0

        bid_price = _round_to_tick(reservation - half, cfg.tick_size)
        ask_price = _round_to_tick(reservation + half, cfg.tick_size)
        # never quote a crossed or locked book
        if bid_price >= ask_price:
            ask_price = bid_price + cfg.tick_size

        post_bid = self.inventory < cfg.inventory_limit
        post_ask = self.inventory > -cfg.inventory_limit

        if post_bid:
            self.bid_price = bid_price
            self.bid_qty_remaining = cfg.order_qty
            self.quotes_log.append((self._global_ts(ts), int(Side.Buy), bid_price))
        if post_ask:
            self.ask_price = ask_price
            self.ask_qty_remaining = cfg.order_qty
            self.quotes_log.append((self._global_ts(ts), int(Side.Sell), ask_price))

        self._last_quote_ts_ns = ts

    def mark_to_market(self, mid: float) -> float:
        return self.cash + self.inventory * mid

    def finish(self) -> None:
        """Tally any still-open quotes into the fill-ratio counters at the end of a run."""
        self._tally_and_clear_quote(Side.Buy)
        self._tally_and_clear_quote(Side.Sell)
