#include <gtest/gtest.h>

#include <vector>

#include "lob/replay_engine.hpp"

using namespace lob;

namespace {

struct RecordingTrader : public Trader {
    int book_updates = 0;
    int trades = 0;
    int fills = 0;
    Qty last_fill_qty = 0;

    void on_book_update(SymbolId, const OrderBook&, Timestamp) override { ++book_updates; }
    void on_trade(SymbolId, Side, Price, Qty, Timestamp) override { ++trades; }
    void on_fill(SymbolId, OrderId, Side, Price, Qty qty, Timestamp) override {
        ++fills;
        last_fill_qty = qty;
    }
};

Message make(MsgType type, OrderId id, Side side, Price price, Qty qty, Timestamp ts = 0,
             OrderId new_id = 0) {
    Message m{};
    m.ts = ts; m.order_id = id; m.new_order_id = new_id; m.price = price; m.qty = qty;
    m.symbol = 1; m.type = type; m.side = side;
    return m;
}

} // namespace

TEST(ReplayEngine, AppliesAddAndUpdatesBook) {
    ReplayEngine engine;
    std::vector<Message> msgs = {
        make(MsgType::Add, 1, Side::Buy, 990000, 100),
        make(MsgType::Add, 2, Side::Sell, 1010000, 200),
    };
    engine.replay(msgs.data(), msgs.size());

    const OrderBook* book = engine.book_if_exists(1);
    ASSERT_NE(book, nullptr);
    Price p; Qty q;
    ASSERT_TRUE(book->best_bid(p, q));
    EXPECT_EQ(p, 990000);
}

TEST(ReplayEngine, ExecuteFiresFillAndTradeCallbacks) {
    RecordingTrader trader;
    ReplayEngine engine(&trader);
    std::vector<Message> msgs = {
        make(MsgType::Add, 1, Side::Sell, 1000000, 100),
        make(MsgType::Execute, 1, Side::Sell, 1000000, 40),
    };
    engine.replay(msgs.data(), msgs.size());

    EXPECT_EQ(trader.fills, 1);
    EXPECT_EQ(trader.trades, 1);
    EXPECT_EQ(trader.last_fill_qty, 40u);
    // 2 messages -> 2 book_update callbacks (Add, Execute)
    EXPECT_EQ(trader.book_updates, 2);
}

TEST(ReplayEngine, DarkTradeOnlyFiresOnTrade) {
    RecordingTrader trader;
    ReplayEngine engine(&trader);
    std::vector<Message> msgs = { make(MsgType::Trade, 0, Side::Buy, 1000000, 10) };
    engine.replay(msgs.data(), msgs.size());

    EXPECT_EQ(trader.trades, 1);
    EXPECT_EQ(trader.fills, 0);
    EXPECT_EQ(trader.book_updates, 0);
}

TEST(ReplayEngine, MultiSymbolBooksAreIndependent) {
    ReplayEngine engine;
    std::vector<Message> msgs = {
        make(MsgType::Add, 1, Side::Buy, 990000, 100),
    };
    msgs[0].symbol = 1;
    Message m2 = make(MsgType::Add, 2, Side::Buy, 500000, 50);
    m2.symbol = 2;
    msgs.push_back(m2);

    engine.replay(msgs.data(), msgs.size());

    Price p; Qty q;
    ASSERT_TRUE(engine.book_for(1).best_bid(p, q));
    EXPECT_EQ(p, 990000);
    ASSERT_TRUE(engine.book_for(2).best_bid(p, q));
    EXPECT_EQ(p, 500000);
}

TEST(ReplayEngine, ReplaceThenExecuteUsesNewOrderId) {
    RecordingTrader trader;
    ReplayEngine engine(&trader);
    std::vector<Message> msgs = {
        make(MsgType::Add, 1, Side::Buy, 1000000, 100),
        make(MsgType::Replace, 1, Side::Buy, 1005000, 120, /*ts=*/0, /*new_id=*/2),
        make(MsgType::Execute, 2, Side::Buy, 1005000, 120),
    };
    engine.replay(msgs.data(), msgs.size());
    EXPECT_EQ(trader.fills, 1);
    EXPECT_EQ(trader.last_fill_qty, 120u);
}
