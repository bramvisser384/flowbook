#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "lob/messages.hpp"

namespace lob {

// A single resting order living inside a preallocated pool. Orders are
// linked into an intrusive doubly-linked list per price level so that
// FIFO (time priority) order within a level is O(1) to maintain, and no
// heap allocation happens on the add/cancel/execute hot path -- only the
// price-level map occasionally allocates a node when a *new* price level
// is created or the last order at a level is removed, which is rare
// relative to per-order traffic.
struct OrderSlot {
    OrderId id = 0;
    Price price = 0;
    Qty qty = 0;
    Side side{};
    std::uint32_t prev = kInvalid; // pool index, intrusive list within a level
    std::uint32_t next = kInvalid;
    bool active = false;

    static constexpr std::uint32_t kInvalid = 0xFFFFFFFFu;
};

struct PriceLevel {
    std::uint32_t head = OrderSlot::kInvalid; // oldest order (front of queue)
    std::uint32_t tail = OrderSlot::kInvalid; // newest order (back of queue)
    Qty total_qty = 0;
    std::uint32_t count = 0;
};

// Result of applying a message to the book, used by the replay loop to
// decide which Trader callbacks to fire. `none` events are still returned
// (rather than using exceptions/optional) to keep the hot path branch-cheap.
struct BookEvent {
    enum class Kind : std::uint8_t { None, Trade, Fill } kind = Kind::None;
    OrderId order_id = 0;
    Side side{};
    Price price = 0;
    Qty qty = 0;
};

// Price-time priority limit order book for a single symbol.
//
// Design notes (hot path = add_order/cancel_order/replace_order/execute_order):
//  - Orders live in a preallocated `pool_` (std::vector<OrderSlot>) reused via
//    a free-list stack (`free_slots_`), so steady-state operation performs
//    zero heap allocation for orders themselves.
//  - `id_index_` maps the exchange-assigned OrderId to a pool slot index.
//    This is the one unordered_map lookup on the hot path (unavoidable
//    without a dense, exchange-guaranteed contiguous id space).
//  - Price levels are kept in a std::map ordered by price (bids descending
//    via std::greater, asks ascending) so best_bid()/best_ask() and
//    depth iteration are O(1)/O(depth). A map node is allocated only when a
//    brand new price level appears and freed only when a level empties --
//    both rare relative to per-order message volume, so amortized
//    allocation cost stays low.
class OrderBook {
public:
    explicit OrderBook(SymbolId symbol, std::size_t reserve_orders = 1 << 16)
        : symbol_(symbol) {
        pool_.reserve(reserve_orders);
        id_index_.reserve(reserve_orders);
    }

    SymbolId symbol() const { return symbol_; }

    // Add a brand new resting order. No book event is produced.
    void add_order(OrderId id, Side side, Price price, Qty qty) {
        std::uint32_t slot = alloc_slot();
        OrderSlot& o = pool_[slot];
        o.id = id;
        o.price = price;
        o.qty = qty;
        o.side = side;
        o.active = true;
        id_index_[id] = slot;

        PriceLevel& level = level_for(side, price);
        link_back(level, slot);
        level.total_qty += qty;
        ++level.count;
    }

    // Cancel (partially or fully) the remaining size of a resting order.
    // qty == 0 means "cancel the full remaining size".
    BookEvent cancel_order(OrderId id, Qty qty) {
        auto it = id_index_.find(id);
        if (it == id_index_.end()) return {};
        std::uint32_t slot = it->second;
        OrderSlot& o = pool_[slot];
        Qty remove_qty = (qty == 0 || qty >= o.qty) ? o.qty : qty;

        PriceLevel& level = level_for(o.side, o.price);
        level.total_qty -= remove_qty;
        o.qty -= remove_qty;

        if (o.qty == 0) {
            unlink(level, slot);
            --level.count;
            erase_level_if_empty(o.side, o.price, level);
            id_index_.erase(it);
            free_slot(slot);
        }
        return {};
    }

    // Cancel-replace: remove `old_id` entirely and add `new_id` at the back
    // of the queue for its (possibly new) price/qty, preserving side.
    void replace_order(OrderId old_id, OrderId new_id, Price new_price, Qty new_qty) {
        auto it = id_index_.find(old_id);
        if (it == id_index_.end()) return;
        Side side = pool_[it->second].side;
        cancel_order(old_id, 0);
        add_order(new_id, side, new_price, new_qty);
    }

    // Apply a fill against a resting order. Returns a Fill event describing
    // the resting side, so the replay loop can invoke on_fill for the
    // passive participant and on_trade for the tape.
    BookEvent execute_order(OrderId id, Qty exec_qty, Price exec_price) {
        auto it = id_index_.find(id);
        if (it == id_index_.end()) return {};
        std::uint32_t slot = it->second;
        OrderSlot& o = pool_[slot];
        Qty fill_qty = exec_qty == 0 ? o.qty : std::min(exec_qty, o.qty);

        PriceLevel& level = level_for(o.side, o.price);
        level.total_qty -= fill_qty;
        o.qty -= fill_qty;

        BookEvent ev;
        ev.kind = BookEvent::Kind::Fill;
        ev.order_id = id;
        ev.side = o.side;
        ev.price = exec_price;
        ev.qty = fill_qty;

        if (o.qty == 0) {
            unlink(level, slot);
            --level.count;
            erase_level_if_empty(o.side, o.price, level);
            id_index_.erase(it);
            free_slot(slot);
        }
        return ev;
    }

    bool best_bid(Price& price, Qty& qty) const {
        if (bids_.empty()) return false;
        price = bids_.begin()->first;
        qty = bids_.begin()->second.total_qty;
        return true;
    }

    bool best_ask(Price& price, Qty& qty) const {
        if (asks_.empty()) return false;
        price = asks_.begin()->first;
        qty = asks_.begin()->second.total_qty;
        return true;
    }

    std::size_t bid_levels() const { return bids_.size(); }
    std::size_t ask_levels() const { return asks_.size(); }
    std::size_t order_count() const { return id_index_.size(); }

    // Sum of resting size across all levels on one side. O(levels); intended
    // for tests/sanity checks, not the hot path.
    std::uint64_t total_bid_qty() const {
        std::uint64_t sum = 0;
        for (auto& [price, level] : bids_) sum += level.total_qty;
        return sum;
    }
    std::uint64_t total_ask_qty() const {
        std::uint64_t sum = 0;
        for (auto& [price, level] : asks_) sum += level.total_qty;
        return sum;
    }

    // Copy up to `depth` levels of resting size on each side, best-first.
    // Used for book snapshots (Python research layer, sanity checks, etc).
    void snapshot(std::size_t depth, std::vector<std::pair<Price, Qty>>& bids_out,
                  std::vector<std::pair<Price, Qty>>& asks_out) const {
        bids_out.clear();
        asks_out.clear();
        for (auto it = bids_.begin(); it != bids_.end() && bids_out.size() < depth; ++it) {
            bids_out.emplace_back(it->first, it->second.total_qty);
        }
        for (auto it = asks_.begin(); it != asks_.end() && asks_out.size() < depth; ++it) {
            asks_out.emplace_back(it->first, it->second.total_qty);
        }
    }

private:
    using BidMap = std::map<Price, PriceLevel, std::greater<Price>>;
    using AskMap = std::map<Price, PriceLevel, std::less<Price>>;

    PriceLevel& level_for(Side side, Price price) {
        if (side == Side::Buy) return bids_[price];
        return asks_[price];
    }

    void erase_level_if_empty(Side side, Price price, PriceLevel& level) {
        if (level.count != 0) return;
        if (side == Side::Buy) bids_.erase(price);
        else asks_.erase(price);
    }

    void link_back(PriceLevel& level, std::uint32_t slot) {
        OrderSlot& o = pool_[slot];
        o.prev = level.tail;
        o.next = OrderSlot::kInvalid;
        if (level.tail != OrderSlot::kInvalid) pool_[level.tail].next = slot;
        level.tail = slot;
        if (level.head == OrderSlot::kInvalid) level.head = slot;
    }

    void unlink(PriceLevel& level, std::uint32_t slot) {
        OrderSlot& o = pool_[slot];
        if (o.prev != OrderSlot::kInvalid) pool_[o.prev].next = o.next;
        else level.head = o.next;
        if (o.next != OrderSlot::kInvalid) pool_[o.next].prev = o.prev;
        else level.tail = o.prev;
        o.prev = o.next = OrderSlot::kInvalid;
        o.active = false;
    }

    std::uint32_t alloc_slot() {
        if (!free_slots_.empty()) {
            std::uint32_t slot = free_slots_.back();
            free_slots_.pop_back();
            return slot;
        }
        pool_.emplace_back();
        return static_cast<std::uint32_t>(pool_.size() - 1);
    }

    void free_slot(std::uint32_t slot) { free_slots_.push_back(slot); }

    SymbolId symbol_;
    std::vector<OrderSlot> pool_;
    std::vector<std::uint32_t> free_slots_;
    std::unordered_map<OrderId, std::uint32_t> id_index_;
    BidMap bids_;
    AskMap asks_;
};

} // namespace lob
