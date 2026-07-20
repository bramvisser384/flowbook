#pragma once

#include "lob/messages.hpp"
#include "lob/order_book.hpp"

namespace lob {

// Pluggable strategy/observer interface driven by the replay loop.
//
// Callbacks fire at most once per replayed message (never inside an inner
// matching loop), so the virtual dispatch cost here is negligible relative
// to per-message processing -- this is what lets the replay engine stay a
// single, simple, deterministic loop while still supporting arbitrary
// C++ or Python (via pybind11 trampoline) strategy implementations.
class Trader {
public:
    virtual ~Trader() = default;

    // Called after every message that changed the book (add/cancel/replace/
    // partial execute). `book` is the up-to-date order book for `symbol`.
    virtual void on_book_update(SymbolId symbol, const OrderBook& book, Timestamp ts) {
        (void)symbol; (void)book; (void)ts;
    }

    // Called once per trade print (aggressor crossing the book), regardless
    // of whether this trader had a resting order involved.
    virtual void on_trade(SymbolId symbol, Side aggressor_side, Price price, Qty qty, Timestamp ts) {
        (void)symbol; (void)aggressor_side; (void)price; (void)qty; (void)ts;
    }

    // Called when one of *this trader's own* resting orders is filled.
    // The replay engine only knows an order is "ours" if it was submitted
    // through the (future) order-entry path; for pure historical replay of
    // third-party orders this is unused and on_trade/on_book_update are the
    // relevant hooks. Kept here so a live/paper trading extension of the
    // engine has a stable place to plug in.
    virtual void on_fill(SymbolId symbol, OrderId order_id, Side side, Price price, Qty qty, Timestamp ts) {
        (void)symbol; (void)order_id; (void)side; (void)price; (void)qty; (void)ts;
    }
};

} // namespace lob
