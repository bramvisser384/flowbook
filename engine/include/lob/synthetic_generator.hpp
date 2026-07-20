#pragma once

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include "lob/messages.hpp"

// ---------------------------------------------------------------------------
// Synthetic ITCH-style message generator.
//
// Real NASDAQ TotalView-ITCH sample files were not reachable/licensable for
// this environment, so message flow is generated synthetically. This file
// documents *how*, so the resulting benchmark/backtest numbers can be judged
// honestly against that fact (see README "Data" section).
//
// Model, per symbol, per trading day:
//   - Event arrivals follow a Poisson process (exponential inter-arrival
//     times) with an underlying rate that occasionally jumps into a
//     "burst" regime (higher intensity for a short run of events), to
//     mimic news/open/close volume spikes.
//   - Event type is drawn from a fixed categorical distribution:
//     Add / Cancel / Replace / Execute / dark Trade.
//   - New limit orders are placed at an exponentially-distributed distance
//     (in ticks) from the current mid price, clamped so they are never
//     immediately marketable (an Add never crosses the opposite side) --
//     this keeps the generated tape unambiguous to replay: Add messages
//     never require the replaying engine to infer an implicit trade.
//   - Order sizes are drawn from a log-normal distribution and rounded to a
//     lot size.
//   - Executes consume the best resting order on the opposite-of-aggressor
//     side (partial or full), which is what actually moves the mid price.
//   - Aggressor side has short-term persistence (`momentum_persistence`):
//     with that probability the next aggressor repeats the previous
//     aggressor's side rather than an independent coin flip. This is a
//     documented, deliberate stylized fact of real order flow (trade-sign
//     autocorrelation / herding -- see e.g. Bouchaud et al. on order flow
//     persistence) and without it the tape is a memoryless random walk with
//     no genuine short-horizon predictability, which would make an
//     adverse-selection filter's momentum/order-flow-imbalance signals
//     pure noise by construction. Set to 0.5 to disable and get an
//     unpredictable (i.i.d. aggressor side) tape.
//   - A generator-local "active order" list per side tracks enough state to
//     pick valid ids for Cancel/Replace/Execute; when it exceeds a max
//     depth, the *oldest, furthest-from-mid* order is force-cancelled via a
//     genuine Cancel message (never silently dropped), which bounds memory
//     while keeping the tape fully self-consistent for any replaying engine.
// ---------------------------------------------------------------------------

namespace lob {

struct GeneratorConfig {
    SymbolId symbol = 1;
    Price start_mid = 1'000'000;     // fixed point: 100.0000
    Price tick_size = 100;           // fixed point: 0.0100 (1 cent)
    std::uint64_t messages = 100000; // target message count for this call
    std::uint64_t trading_day_ns = 6ULL * 3600 * 1'000'000'000ULL; // 6h session

    double add_prob = 0.50;
    double cancel_prob = 0.28;
    double replace_prob = 0.12;
    double execute_prob = 0.09;
    double dark_trade_prob = 0.01; // must sum to 1.0 with the above

    double base_rate_hz = 5000.0;       // events/sec outside of bursts
    // Chance per event to enter a burst. Kept low enough (together with
    // burst_duration_seconds) that bursts stay a *minority* of trading time
    // -- if bursts dominate the session, consecutive bursts chain into one
    // long trend and the whole day degenerates into a single directional
    // regime, which defeats the point of "short, detectable episodes amid
    // otherwise unbiased flow." See README "Data" for the sizing rationale.
    double burst_start_prob = 0.0001;
    double burst_multiplier = 6.0;
    // Bursts are tracked by wall-clock duration (not event count), so their
    // real length is independent of the rate multiplier -- this matters
    // because a directional burst is only *detectable and predictable* by a
    // rolling signal (and only usefully compared against an ex-post markout
    // horizon) if it lasts long enough in real time to be sampled before it
    // ends. See README "Data"/"Strategy" for how this interacts with the
    // adverse-selection filter's evaluation horizon.
    double burst_duration_seconds = 2.0;
    double quote_drift_prob = 0.002; // P(per event) of an unpredictable +-1 tick nudge to mid_
    // During a burst, aggressor side is biased toward a single direction
    // (chosen when the burst starts) with this probability, modeling a
    // sustained informed-flow/news episode rather than a diffuse per-trade
    // persistence -- see emit_execute. 0.5 disables directional bursts.
    double burst_direction_bias = 0.85;

    double mean_offset_ticks = 5.0;   // exponential mean distance from mid
    Qty min_qty = 10, max_qty = 2000, lot_size = 10;
    std::uint32_t max_depth_per_side = 80;
    double momentum_persistence = 0.65; // P(next aggressor side == previous aggressor side); 0.5 = no momentum

    std::uint64_t seed = 42;
};

struct GeneratedDay {
    std::vector<Message> messages;
    Price ending_mid = 0;
};

class SyntheticGenerator {
public:
    explicit SyntheticGenerator(const GeneratorConfig& cfg)
        : cfg_(cfg), rng_(cfg.seed), mid_(cfg.start_mid) {}

    GeneratedDay generate_day() {
        GeneratedDay day;
        day.messages.reserve(cfg_.messages);

        std::uniform_real_distribution<double> unit(0.0, 1.0);
        std::exponential_distribution<double> offset_dist(1.0 / cfg_.mean_offset_ticks);
        std::lognormal_distribution<double> qty_dist(std::log(150.0), 0.9);

        std::uint64_t ts = 0;
        std::uint64_t burst_end_ts = 0;

        for (std::uint64_t i = 0; i < cfg_.messages; ++i) {
            bool in_burst = ts < burst_end_ts;
            double rate = cfg_.base_rate_hz * (in_burst ? cfg_.burst_multiplier : 1.0);
            std::exponential_distribution<double> dt_dist(rate);
            double dt_s = dt_dist(rng_);
            ts += static_cast<std::uint64_t>(dt_s * 1e9);
            in_burst = ts < burst_end_ts;
            if (!in_burst && unit(rng_) < cfg_.burst_start_prob) {
                burst_end_ts = ts + static_cast<std::uint64_t>(cfg_.burst_duration_seconds * 1e9);
                burst_direction_buy_ = unit(rng_) < 0.5;
                in_burst = true;
            }
            burst_remaining_ = in_burst ? 1 : 0;

            // Small independent quote drift, decoupled from trade prints.
            // Kept low: this is symmetric, unpredictable noise on `mid_` by
            // design, and if it's too large relative to the directional
            // burst mechanism above it swamps the very short-horizon
            // predictability that the adverse-selection filter is meant to
            // detect (see README "Data").
            if (unit(rng_) < cfg_.quote_drift_prob) {
                mid_ += (unit(rng_) < 0.5 ? -1 : 1) * cfg_.tick_size;
                mid_ = std::clamp(mid_, cfg_.start_mid / 2, cfg_.start_mid * 3 / 2);
            }

            double u = unit(rng_);
            if (u < cfg_.add_prob) {
                emit_add(day.messages, ts, offset_dist, qty_dist, unit);
            } else if (u < cfg_.add_prob + cfg_.cancel_prob) {
                emit_cancel(day.messages, ts, unit);
            } else if (u < cfg_.add_prob + cfg_.cancel_prob + cfg_.replace_prob) {
                emit_replace(day.messages, ts, offset_dist, qty_dist, unit);
            } else if (u < cfg_.add_prob + cfg_.cancel_prob + cfg_.replace_prob + cfg_.execute_prob) {
                emit_execute(day.messages, ts, qty_dist, unit);
            } else {
                emit_dark_trade(day.messages, ts, qty_dist, unit);
            }
        }

        day.ending_mid = mid_;
        return day;
    }

private:
    struct ActiveOrder { OrderId id; Price price; Qty qty; };

    GeneratorConfig cfg_;
    std::mt19937_64 rng_;
    Price mid_;
    OrderId next_id_ = 1;
    std::vector<ActiveOrder> bids_, asks_;
    int last_aggressor_buy_ = -1; // -1 = none yet, 0 = sell, 1 = buy
    std::uint32_t burst_remaining_ = 0;
    bool burst_direction_buy_ = true;

    Qty round_qty(double raw) const {
        Qty q = static_cast<Qty>(std::max(1.0, raw));
        q = std::max(cfg_.min_qty, std::min(cfg_.max_qty, q));
        return ((q + cfg_.lot_size / 2) / cfg_.lot_size) * cfg_.lot_size;
    }

    template <typename OffsetDist, typename QtyDist, typename UnitDist>
    void emit_add(std::vector<Message>& out, std::uint64_t ts, OffsetDist& offset_dist,
                  QtyDist& qty_dist, UnitDist& unit) {
        bool is_buy = unit(rng_) < 0.5;
        auto offset_ticks = static_cast<Price>(1 + offset_dist(rng_));
        Price price = is_buy ? mid_ - offset_ticks * cfg_.tick_size
                              : mid_ + offset_ticks * cfg_.tick_size;
        // never place a marketable (self-crossing) limit order
        if (is_buy && !asks_.empty()) {
            Price best_ask = min_price(asks_);
            price = std::min(price, best_ask - cfg_.tick_size);
        } else if (!is_buy && !bids_.empty()) {
            Price best_bid = max_price(bids_);
            price = std::max(price, best_bid + cfg_.tick_size);
        }
        Qty qty = round_qty(qty_dist(rng_));
        OrderId id = next_id_++;

        Message m{};
        m.ts = ts; m.order_id = id; m.price = price; m.qty = qty;
        m.symbol = cfg_.symbol; m.type = MsgType::Add; m.side = is_buy ? Side::Buy : Side::Sell;
        out.push_back(m);

        auto& side_list = is_buy ? bids_ : asks_;
        side_list.push_back({id, price, qty});
        prune_if_needed(out, ts, side_list, is_buy);
    }

    void prune_if_needed(std::vector<Message>& out, std::uint64_t ts,
                          std::vector<ActiveOrder>& side_list, bool is_buy) {
        if (side_list.size() <= cfg_.max_depth_per_side) return;
        // force-cancel the resting order furthest from mid (oldest/least competitive)
        std::size_t worst_idx = 0;
        Price worst_dist = -1;
        for (std::size_t i = 0; i < side_list.size(); ++i) {
            Price dist = is_buy ? (mid_ - side_list[i].price) : (side_list[i].price - mid_);
            if (dist > worst_dist) { worst_dist = dist; worst_idx = i; }
        }
        Message m{};
        m.ts = ts; m.order_id = side_list[worst_idx].id; m.qty = 0;
        m.symbol = cfg_.symbol; m.type = MsgType::Cancel;
        m.side = is_buy ? Side::Buy : Side::Sell;
        out.push_back(m);
        side_list.erase(side_list.begin() + static_cast<long>(worst_idx));
    }

    template <typename UnitDist>
    void emit_cancel(std::vector<Message>& out, std::uint64_t ts, UnitDist& unit) {
        bool want_buy = unit(rng_) < 0.5;
        auto& side_list = want_buy ? bids_ : asks_;
        auto& other_list = want_buy ? asks_ : bids_;
        if (side_list.empty()) {
            if (other_list.empty()) return;
            cancel_from(out, ts, other_list, !want_buy, unit);
        } else {
            cancel_from(out, ts, side_list, want_buy, unit);
        }
    }

    template <typename UnitDist>
    void cancel_from(std::vector<Message>& out, std::uint64_t ts,
                      std::vector<ActiveOrder>& side_list, bool is_buy, UnitDist& unit) {
        std::size_t idx = static_cast<std::size_t>(unit(rng_) * static_cast<double>(side_list.size()));
        idx = std::min(idx, side_list.size() - 1);
        bool full = unit(rng_) < 0.7;
        Qty remove_qty = full ? 0 : std::max<Qty>(1, static_cast<Qty>(side_list[idx].qty * (0.2 + 0.5 * unit(rng_))));

        Message m{};
        m.ts = ts; m.order_id = side_list[idx].id; m.qty = remove_qty;
        m.symbol = cfg_.symbol; m.type = MsgType::Cancel; m.side = is_buy ? Side::Buy : Side::Sell;
        out.push_back(m);

        if (full || remove_qty >= side_list[idx].qty) {
            side_list.erase(side_list.begin() + static_cast<long>(idx));
        } else {
            side_list[idx].qty -= remove_qty;
        }
    }

    template <typename OffsetDist, typename QtyDist, typename UnitDist>
    void emit_replace(std::vector<Message>& out, std::uint64_t ts, OffsetDist& offset_dist,
                       QtyDist& qty_dist, UnitDist& unit) {
        bool want_buy = unit(rng_) < 0.5;
        auto& side_list = want_buy ? bids_ : asks_;
        if (side_list.empty()) { emit_add(out, ts, offset_dist, qty_dist, unit); return; }
        std::size_t idx = static_cast<std::size_t>(unit(rng_) * static_cast<double>(side_list.size()));
        idx = std::min(idx, side_list.size() - 1);
        OrderId old_id = side_list[idx].id;

        auto offset_ticks = static_cast<Price>(1 + offset_dist(rng_));
        Price price = want_buy ? mid_ - offset_ticks * cfg_.tick_size
                                : mid_ + offset_ticks * cfg_.tick_size;
        auto& opposite = want_buy ? asks_ : bids_;
        if (want_buy && !opposite.empty()) price = std::min(price, min_price(opposite) - cfg_.tick_size);
        if (!want_buy && !opposite.empty()) price = std::max(price, max_price(opposite) + cfg_.tick_size);
        Qty qty = round_qty(qty_dist(rng_));
        OrderId new_id = next_id_++;

        Message m{};
        m.ts = ts; m.order_id = old_id; m.new_order_id = new_id; m.price = price; m.qty = qty;
        m.symbol = cfg_.symbol; m.type = MsgType::Replace; m.side = want_buy ? Side::Buy : Side::Sell;
        out.push_back(m);

        side_list.erase(side_list.begin() + static_cast<long>(idx));
        side_list.push_back({new_id, price, qty});
        prune_if_needed(out, ts, side_list, want_buy);
    }

    template <typename QtyDist, typename UnitDist>
    void emit_execute(std::vector<Message>& out, std::uint64_t ts, QtyDist& qty_dist, UnitDist& unit) {
        bool aggressor_buy;
        if (burst_remaining_ > 0) {
            // Sustained directional episode: strongly (not exclusively) biased
            // toward burst_direction_buy_ for the whole burst, which is what
            // makes it detectable (and forward-predictable) by a rolling
            // order-flow-imbalance/momentum signal computed a few trades
            // before a fill -- unlike the weaker, faster-decaying per-trade
            // momentum_persistence below, which only shapes the tape's
            // short-lag autocorrelation without a sustained regime.
            aggressor_buy = unit(rng_) < cfg_.burst_direction_bias ? burst_direction_buy_ : !burst_direction_buy_;
        } else if (last_aggressor_buy_ < 0) {
            aggressor_buy = unit(rng_) < 0.5;
        } else {
            bool repeat = unit(rng_) < cfg_.momentum_persistence;
            aggressor_buy = repeat ? (last_aggressor_buy_ == 1) : (last_aggressor_buy_ != 1);
        }
        auto& resting = aggressor_buy ? asks_ : bids_;
        if (resting.empty()) return;
        std::size_t best_idx = aggressor_buy ? argmin_price(resting) : argmax_price(resting);
        Price price = resting[best_idx].price;
        Qty available = resting[best_idx].qty;
        Qty trade_qty = std::min<Qty>(available, round_qty(qty_dist(rng_) * 0.5));
        trade_qty = std::max<Qty>(cfg_.lot_size, trade_qty);
        trade_qty = std::min(trade_qty, available);

        Message m{};
        m.ts = ts; m.order_id = resting[best_idx].id; m.price = price; m.qty = trade_qty;
        m.symbol = cfg_.symbol; m.type = MsgType::Execute;
        m.side = aggressor_buy ? Side::Sell : Side::Buy; // side of the resting order
        out.push_back(m);
        last_aggressor_buy_ = aggressor_buy ? 1 : 0;

        mid_ = price; // last trade sets the reference mid for subsequent placement
        if (trade_qty >= available) resting.erase(resting.begin() + static_cast<long>(best_idx));
        else resting[best_idx].qty -= trade_qty;
    }

    template <typename QtyDist, typename UnitDist>
    void emit_dark_trade(std::vector<Message>& out, std::uint64_t ts, QtyDist& qty_dist, UnitDist& unit) {
        bool buy_side = unit(rng_) < 0.5;
        Message m{};
        m.ts = ts; m.price = mid_; m.qty = round_qty(qty_dist(rng_) * 0.3);
        m.symbol = cfg_.symbol; m.type = MsgType::Trade; m.side = buy_side ? Side::Buy : Side::Sell;
        out.push_back(m);
    }

    static Price min_price(const std::vector<ActiveOrder>& v) {
        return std::min_element(v.begin(), v.end(), [](auto& a, auto& b) { return a.price < b.price; })->price;
    }
    static Price max_price(const std::vector<ActiveOrder>& v) {
        return std::max_element(v.begin(), v.end(), [](auto& a, auto& b) { return a.price < b.price; })->price;
    }
    static std::size_t argmin_price(const std::vector<ActiveOrder>& v) {
        return static_cast<std::size_t>(std::min_element(v.begin(), v.end(),
            [](auto& a, auto& b) { return a.price < b.price; }) - v.begin());
    }
    static std::size_t argmax_price(const std::vector<ActiveOrder>& v) {
        return static_cast<std::size_t>(std::max_element(v.begin(), v.end(),
            [](auto& a, auto& b) { return a.price < b.price; }) - v.begin());
    }
};

} // namespace lob
