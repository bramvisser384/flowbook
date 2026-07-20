"""A Trader subclass that records engine callbacks for later pandas analysis."""

from __future__ import annotations

import pandas as pd

from lob_engine import Trader


class BookRecorder(Trader):
    """Records book snapshots, trades, and fills as the C++ engine replays.

    Book snapshots can be subsampled (`snapshot_every_n`) since a full tick
    is emitted per book-changing message and a multi-day replay can have
    tens of millions of them; trades and fills are always recorded in full
    since they are far rarer and are what PnL/metrics are computed from.
    """

    def __init__(self, snapshot_every_n: int = 1):
        super().__init__()
        self.snapshot_every_n = max(1, snapshot_every_n)
        self._update_count = 0
        self.book_rows: list[tuple] = []
        self.trade_rows: list[tuple] = []
        self.fill_rows: list[tuple] = []

    def on_book_update(self, symbol, book, ts):
        self._update_count += 1
        if self._update_count % self.snapshot_every_n != 0:
            return
        bid = book.best_bid()
        ask = book.best_ask()
        self.book_rows.append((
            ts, symbol,
            bid[0] if bid else None, bid[1] if bid else None,
            ask[0] if ask else None, ask[1] if ask else None,
        ))

    def on_trade(self, symbol, side, price, qty, ts):
        self.trade_rows.append((ts, symbol, int(side), price, qty))

    def on_fill(self, symbol, order_id, side, price, qty, ts):
        self.fill_rows.append((ts, symbol, order_id, int(side), price, qty))

    def book_frame(self) -> pd.DataFrame:
        df = pd.DataFrame(self.book_rows, columns=[
            "ts", "symbol", "bid_price", "bid_qty", "ask_price", "ask_qty",
        ])
        for col in ("bid_price", "ask_price"):
            df[col] = df[col] / 10000.0
        df["mid"] = (df["bid_price"] + df["ask_price"]) / 2.0
        return df

    def trade_frame(self) -> pd.DataFrame:
        df = pd.DataFrame(self.trade_rows, columns=["ts", "symbol", "side", "price", "qty"])
        if not df.empty:
            df["price"] = df["price"] / 10000.0
        return df

    def fill_frame(self) -> pd.DataFrame:
        df = pd.DataFrame(self.fill_rows, columns=["ts", "symbol", "order_id", "side", "price", "qty"])
        if not df.empty:
            df["price"] = df["price"] / 10000.0
        return df

    def to_frames(self) -> dict:
        return {
            "book": self.book_frame(),
            "trades": self.trade_frame(),
            "fills": self.fill_frame(),
        }
