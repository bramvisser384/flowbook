"""Avellaneda-Stoikov inventory-aware market making strategy + adverse-selection filter.

Everything here is a `lob_research`/`lob_engine` `Trader` subclass: it is
driven purely by callbacks from the C++ replay engine (`on_book_update`,
`on_trade`), never by re-implemented matching logic. See README "Strategy"
for the fill-simulation assumption this backtester relies on (there is no
live order-entry path in the engine, so passive fills are simulated by
"touch": a resting quote is assumed filled when the historical tape prints
at or through its price -- see `AvellanedaStoikovStrategy._maybe_fill`).
"""

from strategy.config import AdverseSelectionFilterConfig, AvellanedaStoikovConfig
from strategy.adverse_selection_filter import AdverseSelectionFilter
from strategy.avellaneda_stoikov import AvellanedaStoikovStrategy

__all__ = [
    "AvellanedaStoikovConfig",
    "AdverseSelectionFilterConfig",
    "AdverseSelectionFilter",
    "AvellanedaStoikovStrategy",
]
