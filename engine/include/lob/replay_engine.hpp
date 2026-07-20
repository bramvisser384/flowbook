#pragma once

#include <cstddef>
#include <unordered_map>

#include "lob/messages.hpp"
#include "lob/order_book.hpp"
#include "lob/trader.hpp"

namespace lob {

// Single-threaded, deterministic replay of a message log.
//
// `replay()` is the hot loop: for each message it looks up (or lazily
// creates) the OrderBook for that message's symbol, mutates it, and fires
// the appropriate Trader callback. Everything here is non-virtual except
// the Trader callbacks themselves, and those fire at most once per message.
class ReplayEngine {
public:
    explicit ReplayEngine(Trader* trader = nullptr) : trader_(trader) {}

    void set_trader(Trader* trader) { trader_ = trader; }

    OrderBook& book_for(SymbolId symbol) {
        auto it = books_.find(symbol);
        if (it != books_.end()) return it->second;
        auto [ins, _] = books_.emplace(symbol, OrderBook(symbol));
        return ins->second;
    }

    const OrderBook* book_if_exists(SymbolId symbol) const {
        auto it = books_.find(symbol);
        return it == books_.end() ? nullptr : &it->second;
    }

    // Apply a contiguous run of messages. Returns the number processed.
    // This is the function the benchmark harness times.
    std::size_t replay(const Message* msgs, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            apply(msgs[i]);
        }
        return count;
    }

    inline void apply(const Message& m) {
        OrderBook& book = book_for(m.symbol);
        switch (m.type) {
            case MsgType::Add: {
                book.add_order(m.order_id, m.side, m.price, m.qty);
                if (trader_) trader_->on_book_update(m.symbol, book, m.ts);
                break;
            }
            case MsgType::Cancel: {
                book.cancel_order(m.order_id, m.qty);
                if (trader_) trader_->on_book_update(m.symbol, book, m.ts);
                break;
            }
            case MsgType::Replace: {
                book.replace_order(m.order_id, m.new_order_id, m.price, m.qty);
                if (trader_) trader_->on_book_update(m.symbol, book, m.ts);
                break;
            }
            case MsgType::Execute: {
                BookEvent ev = book.execute_order(m.order_id, m.qty, m.price);
                if (trader_) {
                    if (ev.kind == BookEvent::Kind::Fill) {
                        trader_->on_fill(m.symbol, ev.order_id, ev.side, ev.price, ev.qty, m.ts);
                        trader_->on_trade(m.symbol, m.side, ev.price, ev.qty, m.ts);
                    }
                    trader_->on_book_update(m.symbol, book, m.ts);
                }
                break;
            }
            case MsgType::Trade: {
                if (trader_) trader_->on_trade(m.symbol, m.side, m.price, m.qty, m.ts);
                break;
            }
        }
    }

private:
    Trader* trader_;
    std::unordered_map<SymbolId, OrderBook> books_;
};

} // namespace lob
