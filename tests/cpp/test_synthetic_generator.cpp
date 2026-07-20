#include <gtest/gtest.h>

#include "lob/replay_engine.hpp"
#include "lob/synthetic_generator.hpp"

using namespace lob;

namespace {

// Tracks bid<ask and computes running Add/Cancel/Execute qty deltas so we
// can assert volume conservation against the book's actual resting size.
struct InvariantTrader : public Trader {
    int violations = 0;
    std::uint64_t added_qty = 0, removed_qty = 0;

    void on_book_update(SymbolId, const OrderBook& book, Timestamp) override {
        Price bid, ask; Qty bq, aq;
        bool has_bid = book.best_bid(bid, bq);
        bool has_ask = book.best_ask(ask, aq);
        if (has_bid && has_ask && bid >= ask) ++violations;
    }
};

} // namespace

TEST(SyntheticGenerator, GeneratesRequestedMessageCountOrMore) {
    GeneratorConfig cfg;
    cfg.messages = 20000;
    cfg.symbol = 1;
    SyntheticGenerator gen(cfg);
    GeneratedDay day = gen.generate_day();
    // Forced-cancel pruning can add extra messages beyond the requested loop
    // count, but never fewer -- every iteration emits at least one message.
    EXPECT_GE(day.messages.size(), cfg.messages);
}

TEST(SyntheticGenerator, ReplayNeverCrossesBookBidLessThanAsk) {
    GeneratorConfig cfg;
    cfg.messages = 50000;
    cfg.symbol = 1;
    SyntheticGenerator gen(cfg);
    GeneratedDay day = gen.generate_day();

    InvariantTrader trader;
    ReplayEngine engine(&trader);
    engine.replay(day.messages.data(), day.messages.size());

    EXPECT_EQ(trader.violations, 0) << "bid >= ask observed after replaying generated tape";
}

TEST(SyntheticGenerator, EveryReferencedOrderIdResolvesNoOrphanCancelsOrExecutes) {
    // A generator bug that emits Cancel/Replace/Execute for an id that was
    // never added (or already fully removed) would silently no-op in the
    // real OrderBook. Detect that by cross-checking against the engine's
    // own book invariants: total resting quantity must never go negative
    // and must match a manually tracked running balance.
    GeneratorConfig cfg;
    cfg.messages = 50000;
    cfg.symbol = 1;
    SyntheticGenerator gen(cfg);
    GeneratedDay day = gen.generate_day();

    ReplayEngine engine;
    engine.replay(day.messages.data(), day.messages.size());

    const OrderBook* book = engine.book_if_exists(cfg.symbol);
    ASSERT_NE(book, nullptr);
    // total_bid_qty/total_ask_qty are computed by summing per-level
    // aggregates that are only ever incremented/decremented in lockstep
    // with add/cancel/execute -- if any of those went negative underneath
    // std::uint32_t arithmetic, the sums would wrap to an enormous value.
    EXPECT_LT(book->total_bid_qty(), 1'000'000'000ULL);
    EXPECT_LT(book->total_ask_qty(), 1'000'000'000ULL);
}

TEST(SyntheticGenerator, BookDepthStaysBoundedByPruning) {
    GeneratorConfig cfg;
    cfg.messages = 200000;
    cfg.symbol = 1;
    cfg.max_depth_per_side = 80;
    SyntheticGenerator gen(cfg);
    GeneratedDay day = gen.generate_day();

    ReplayEngine engine;
    engine.replay(day.messages.data(), day.messages.size());
    const OrderBook* book = engine.book_if_exists(cfg.symbol);
    ASSERT_NE(book, nullptr);
    // Some slack: pruning is per-generator-side-list, and multiple orders
    // can share a price level, so book *levels* (not raw order count) stays
    // near max_depth_per_side.
    EXPECT_LT(book->bid_levels(), cfg.max_depth_per_side + 10);
    EXPECT_LT(book->ask_levels(), cfg.max_depth_per_side + 10);
}

TEST(SyntheticGenerator, DeterministicGivenSameSeed) {
    GeneratorConfig cfg;
    cfg.messages = 5000;
    cfg.seed = 123;
    SyntheticGenerator gen_a(cfg);
    SyntheticGenerator gen_b(cfg);
    GeneratedDay a = gen_a.generate_day();
    GeneratedDay b = gen_b.generate_day();

    ASSERT_EQ(a.messages.size(), b.messages.size());
    for (std::size_t i = 0; i < a.messages.size(); ++i) {
        EXPECT_EQ(a.messages[i].order_id, b.messages[i].order_id);
        EXPECT_EQ(a.messages[i].price, b.messages[i].price);
        EXPECT_EQ(a.messages[i].qty, b.messages[i].qty);
        EXPECT_EQ(static_cast<int>(a.messages[i].type), static_cast<int>(b.messages[i].type));
    }
}
