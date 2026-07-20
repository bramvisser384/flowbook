"""Adverse-selection ("toxic fill") classifier.

A fill is toxic when the price keeps moving against the side we just
transacted on -- i.e. we bought right before the market fell, or sold right
before it rose. This module defines a small, fully documented, rule-based
classifier (no ML) driven by three signals, each computed only from
information available strictly *before* the candidate fill:

  1. Order-flow imbalance over a rolling window of recent trade prints.
     `on_trade(side=...)` reports the side of the *resting* order that was
     hit. A resting Sell getting hit means a buy aggressor lifted the
     offer (bullish pressure); a resting Buy getting hit means a sell
     aggressor hit the bid (bearish pressure). We track
         imbalance = (#resting-Sell-hit - #resting-Buy-hit) / window
     A strongly negative imbalance right before we'd fill on our bid (i.e.
     we'd be buying) means recent flow has been dominated by sellers --
     adverse selection risk. Symmetric for asks with positive imbalance.

  2. Short-term price momentum: (latest trade price - trade price
     `window_trades` prints ago), in ticks. Trending down right before a
     bid fill, or trending up right before an ask fill, is toxic.

  3. Consecutive same-side fill streak (this strategy's own fill history):
     `consecutive_same_side_streak` or more fills in a row on the same side
     is treated as a proxy for "quote skew should have widened after the
     first one or two fills" -- i.e. we're being run over -- and flags
     further same-side fills as toxic until a fill on the other side (or a
     quote refresh) resets the streak.

A candidate fill is toxic if *any* signal fires (documented as an OR, not a
weighted score, to keep the rule auditable and reproducible).
"""

from __future__ import annotations

from collections import deque

from lob_engine import Side

from strategy.config import AdverseSelectionFilterConfig


class AdverseSelectionFilter:
    def __init__(self, config: AdverseSelectionFilterConfig, tick_size: float):
        self.config = config
        self.tick_size = tick_size
        self._trade_sides: deque[int] = deque(maxlen=config.window_trades)
        self._trade_prices: deque[float] = deque(maxlen=config.window_trades)
        self._same_side_streak = 0
        self._last_fill_side: int | None = None

    def observe_trade(self, resting_side: Side, price: float) -> None:
        """Feed every historical trade print (called from on_trade)."""
        self._trade_sides.append(int(resting_side))
        self._trade_prices.append(price)

    def observe_fill(self, our_side: int) -> None:
        """Feed our own realized fills (called after a fill is accepted)."""
        if self._last_fill_side == our_side:
            self._same_side_streak += 1
        else:
            self._same_side_streak = 1
        self._last_fill_side = our_side

    def reset_streak(self) -> None:
        self._same_side_streak = 0
        self._last_fill_side = None

    def order_flow_imbalance(self) -> float:
        if not self._trade_sides:
            return 0.0
        sell_hit = sum(1 for s in self._trade_sides if s == int(Side.Sell))
        buy_hit = sum(1 for s in self._trade_sides if s == int(Side.Buy))
        return (sell_hit - buy_hit) / len(self._trade_sides)

    def momentum_ticks(self) -> float:
        if len(self._trade_prices) < 2:
            return 0.0
        return (self._trade_prices[-1] - self._trade_prices[0]) / self.tick_size

    def is_toxic(self, candidate_side: int) -> bool:
        """`candidate_side`: the side WE would transact on if this fill is accepted
        (Side.Buy if we'd be buying via our resting bid, Side.Sell if selling)."""
        imbalance = self.order_flow_imbalance()
        momentum = self.momentum_ticks()

        if candidate_side == int(Side.Buy):
            if imbalance <= -self.config.imbalance_threshold:
                return True
            if momentum <= -self.config.momentum_threshold_ticks:
                return True
        else:
            if imbalance >= self.config.imbalance_threshold:
                return True
            if momentum >= self.config.momentum_threshold_ticks:
                return True

        if self._same_side_streak >= self.config.consecutive_same_side_streak and \
                self._last_fill_side == candidate_side:
            return True

        return False
