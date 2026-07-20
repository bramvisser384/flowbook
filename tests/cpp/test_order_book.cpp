#include <gtest/gtest.h>

#include "lob/order_book.hpp"

using namespace lob;

TEST(OrderBook, AddSetsBestBidAndAsk) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 990000, 100);
    book.add_order(2, Side::Sell, 1010000, 200);

    Price p; Qty q;
    ASSERT_TRUE(book.best_bid(p, q));
    EXPECT_EQ(p, 990000);
    EXPECT_EQ(q, 100u);

    ASSERT_TRUE(book.best_ask(p, q));
    EXPECT_EQ(p, 1010000);
    EXPECT_EQ(q, 200u);
}

TEST(OrderBook, PriceTimePriorityWithinLevel) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 1000000, 100);
    book.add_order(2, Side::Buy, 1000000, 50); // same price, later -> queued behind order 1

    // Executing should fill the resting order at the front of the queue first.
    // We can't directly inspect FIFO order via the public API, so verify
    // indirectly: fully executing order 1 (front) should not disturb order 2's
    // remaining size, and the level's aggregate qty should drop only by
    // order 1's size.
    BookEvent ev = book.execute_order(1, 100, 1000000);
    EXPECT_EQ(ev.kind, BookEvent::Kind::Fill);
    EXPECT_EQ(ev.qty, 100u);

    Price p; Qty q;
    ASSERT_TRUE(book.best_bid(p, q));
    EXPECT_EQ(p, 1000000);
    EXPECT_EQ(q, 50u); // only order 2 remains
}

TEST(OrderBook, MultipleLevelsOrderedCorrectly) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 990000, 10);
    book.add_order(2, Side::Buy, 1000000, 10); // better bid
    book.add_order(3, Side::Buy, 980000, 10);

    Price p; Qty q;
    ASSERT_TRUE(book.best_bid(p, q));
    EXPECT_EQ(p, 1000000); // highest bid wins
    EXPECT_EQ(book.bid_levels(), 3u);

    book.add_order(4, Side::Sell, 1030000, 10);
    book.add_order(5, Side::Sell, 1020000, 10); // better ask
    ASSERT_TRUE(book.best_ask(p, q));
    EXPECT_EQ(p, 1020000); // lowest ask wins
}

TEST(OrderBook, CancelFullRemovesOrderAndEmptyLevel) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 1000000, 100);
    EXPECT_EQ(book.bid_levels(), 1u);

    book.cancel_order(1, 0); // 0 == full cancel
    EXPECT_EQ(book.bid_levels(), 0u);
    EXPECT_EQ(book.order_count(), 0u);

    Price p; Qty q;
    EXPECT_FALSE(book.best_bid(p, q));
}

TEST(OrderBook, CancelPartialReducesQtyButKeepsOrder) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 1000000, 100);
    book.cancel_order(1, 40);

    Price p; Qty q;
    ASSERT_TRUE(book.best_bid(p, q));
    EXPECT_EQ(q, 60u);
    EXPECT_EQ(book.order_count(), 1u);
}

TEST(OrderBook, ReplacePreservesSideMovesToNewPriceAndBackOfQueue) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 1000000, 100);
    book.replace_order(1, 2, 1005000, 150);

    EXPECT_EQ(book.order_count(), 1u);
    Price p; Qty q;
    ASSERT_TRUE(book.best_bid(p, q));
    EXPECT_EQ(p, 1005000);
    EXPECT_EQ(q, 150u);

    // old id must no longer be cancellable/executable
    BookEvent ev = book.cancel_order(1, 0);
    EXPECT_EQ(ev.kind, BookEvent::Kind::None);
}

TEST(OrderBook, ExecutePartialLeavesRemainderResting) {
    OrderBook book(1);
    book.add_order(1, Side::Sell, 1000000, 100);
    BookEvent ev = book.execute_order(1, 30, 1000000);

    EXPECT_EQ(ev.kind, BookEvent::Kind::Fill);
    EXPECT_EQ(ev.qty, 30u);
    EXPECT_EQ(ev.side, Side::Sell);

    Price p; Qty q;
    ASSERT_TRUE(book.best_ask(p, q));
    EXPECT_EQ(q, 70u);
    EXPECT_EQ(book.order_count(), 1u);
}

TEST(OrderBook, ExecuteFullRemovesOrderAndLevel) {
    OrderBook book(1);
    book.add_order(1, Side::Sell, 1000000, 100);
    BookEvent ev = book.execute_order(1, 100, 1000000);

    EXPECT_EQ(ev.kind, BookEvent::Kind::Fill);
    EXPECT_EQ(book.ask_levels(), 0u);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(OrderBook, UnknownOrderIdIsNoOp) {
    OrderBook book(1);
    BookEvent ev1 = book.cancel_order(999, 0);
    BookEvent ev2 = book.execute_order(999, 10, 1000000);
    EXPECT_EQ(ev1.kind, BookEvent::Kind::None);
    EXPECT_EQ(ev2.kind, BookEvent::Kind::None);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(OrderBook, SnapshotReturnsBestFirstUpToDepth) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 990000, 10);
    book.add_order(2, Side::Buy, 1000000, 20);
    book.add_order(3, Side::Buy, 980000, 30);

    std::vector<std::pair<Price, Qty>> bids, asks;
    book.snapshot(2, bids, asks);
    ASSERT_EQ(bids.size(), 2u);
    EXPECT_EQ(bids[0].first, 1000000);
    EXPECT_EQ(bids[1].first, 990000);
}

TEST(OrderBook, SlotReuseAfterFullRemovalDoesNotLeakState) {
    OrderBook book(1);
    book.add_order(1, Side::Buy, 1000000, 100);
    book.cancel_order(1, 0);
    // A fresh add should be able to reuse the freed pool slot without any
    // stale linkage from order 1 leaking into the new order's level.
    book.add_order(2, Side::Buy, 1010000, 50);

    Price p; Qty q;
    ASSERT_TRUE(book.best_bid(p, q));
    EXPECT_EQ(p, 1010000);
    EXPECT_EQ(q, 50u);
    EXPECT_EQ(book.order_count(), 1u);
}
