"""Fan a single replay's callbacks out to multiple Trader instances.

Used by the backtester to run the baseline and adverse-selection-filtered
strategy variants off of a *single* replay pass (both are pure passive
observers of the same historical tape -- neither strategy's touch-fill
simulation mutates the real order book -- so there is no correctness reason
to replay the data twice, only a performance one).
"""

from __future__ import annotations

from lob_engine import Trader


class MultiTrader(Trader):
    def __init__(self, traders: list[Trader]):
        super().__init__()
        self._traders = traders

    def on_book_update(self, symbol, book, ts):
        for t in self._traders:
            t.on_book_update(symbol, book, ts)

    def on_trade(self, symbol, side, price, qty, ts):
        for t in self._traders:
            t.on_trade(symbol, side, price, qty, ts)

    def on_fill(self, symbol, order_id, side, price, qty, ts):
        for t in self._traders:
            t.on_fill(symbol, order_id, side, price, qty, ts)
