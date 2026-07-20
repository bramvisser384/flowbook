"""Unit tests for the Avellaneda-Stoikov strategy + adverse-selection filter.

These drive the strategy directly via its Trader callbacks with a small
fake order book (duck-typed: only `best_bid()`/`best_ask()` are used by
`on_book_update`), so they run in milliseconds and don't depend on a built
dataset -- full engine-driven integration is covered by
tests/python/test_bindings.py and the backtester itself.
"""

from lob_engine import Side

from strategy.adverse_selection_filter import AdverseSelectionFilter
from strategy.avellaneda_stoikov import AvellanedaStoikovStrategy
from strategy.config import AdverseSelectionFilterConfig, AvellanedaStoikovConfig

TICK = 100  # fixed-point ticks (1 cent) matching lob.Price scaling (*10000)


class FakeBook:
    def __init__(self, bid_price_ticks, ask_price_ticks, bid_qty=1000, ask_qty=1000):
        self._bid = (bid_price_ticks, bid_qty)
        self._ask = (ask_price_ticks, ask_qty)

    def best_bid(self):
        return self._bid

    def best_ask(self):
        return self._ask


def make_strategy(**overrides):
    cfg = AvellanedaStoikovConfig(quote_refresh_seconds=0.0, **overrides)
    return AvellanedaStoikovStrategy(cfg)


def test_zero_inventory_quotes_symmetric_around_mid():
    strat = make_strategy()
    book = FakeBook(999_900, 1_000_100)  # mid = 100.00
    strat.on_book_update(1, book, ts=0)

    assert strat.bid_price is not None and strat.ask_price is not None
    mid = 100.00
    assert abs((mid - strat.bid_price) - (strat.ask_price - mid)) < 1e-9


def test_long_inventory_skews_reservation_price_down():
    strat = make_strategy()
    book = FakeBook(999_900, 1_000_100)
    strat.on_book_update(1, book, ts=0)
    baseline_bid = strat.bid_price

    strat.inventory = 400  # simulate being long, without going through fills
    strat.on_book_update(1, book, ts=int(2e9))  # past quote_refresh -> requotes

    assert strat.bid_price < baseline_bid, "long inventory should skew quotes down to encourage selling"


def test_touch_fill_updates_inventory_and_cash():
    strat = make_strategy(order_qty=100)
    book = FakeBook(999_900, 1_000_100)
    strat.on_book_update(1, book, ts=0)
    bid_price_ticks = int(round(strat.bid_price * 10000))

    strat.on_trade(1, Side.Buy, bid_price_ticks, 50, ts=int(1e9))

    assert strat.inventory == 50
    assert strat.cash < 0
    assert len(strat.fills) == 1


def test_adverse_selection_filter_blocks_toxic_fill_when_enabled():
    filter_cfg = AdverseSelectionFilterConfig(window_trades=5, imbalance_threshold=0.5, momentum_threshold_ticks=100)
    strat = make_strategy(order_qty=100, use_adverse_selection_filter=True)
    strat._filter = AdverseSelectionFilter(filter_cfg, tick_size=0.01)

    book = FakeBook(999_900, 1_000_100)
    strat.on_book_update(1, book, ts=0)

    # Manufacture strong sell-side order-flow imbalance (resting buys getting hit)
    # right before a trade would touch our bid -- this should read as toxic.
    for i in range(5):
        strat.on_trade(1, Side.Buy, 999_900 - i * 10, 20, ts=int(i * 1e8))

    bid_price_ticks = int(round(strat.bid_price * 10000))
    strat.on_trade(1, Side.Buy, bid_price_ticks, 50, ts=int(6e8))

    assert strat.inventory == 0
    assert strat.rejected_toxic_count >= 1


def test_adverse_selection_filter_disabled_accepts_same_fill():
    strat = make_strategy(order_qty=100, use_adverse_selection_filter=False)
    book = FakeBook(999_900, 1_000_100)
    strat.on_book_update(1, book, ts=0)
    for i in range(5):
        strat.on_trade(1, Side.Buy, 999_900 - i * 10, 20, ts=int(i * 1e8))

    bid_price_ticks = int(round(strat.bid_price * 10000))
    strat.on_trade(1, Side.Buy, bid_price_ticks, 50, ts=int(6e8))

    assert strat.inventory == 50
    assert strat.rejected_toxic_count == 0
