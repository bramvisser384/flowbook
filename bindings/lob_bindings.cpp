// pybind11 bindings exposing the C++ replay engine to Python.
//
// Design: Python never re-implements matching logic. It configures a
// ReplayEngine, hands it a Trader subclass (a Python class deriving from
// lob_engine.Trader, dispatched back into Python via the PyTrader
// trampoline below), points it at one or more on-disk message logs, and
// receives book/trade/fill callbacks as the C++ engine replays -- exactly
// the same code path exercised by the benchmark harness and the C++ tests.

#include <pybind11/functional.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "lob/message_log.hpp"
#include "lob/messages.hpp"
#include "lob/order_book.hpp"
#include "lob/replay_engine.hpp"
#include "lob/synthetic_generator.hpp"

namespace py = pybind11;
using namespace lob;

namespace {

// Trampoline: lets a Python subclass override on_book_update/on_trade/on_fill.
class PyTrader : public Trader {
public:
    using Trader::Trader;

    void on_book_update(SymbolId symbol, const OrderBook& book, Timestamp ts) override {
        PYBIND11_OVERRIDE(void, Trader, on_book_update, symbol, book, ts);
    }
    void on_trade(SymbolId symbol, Side side, Price price, Qty qty, Timestamp ts) override {
        PYBIND11_OVERRIDE(void, Trader, on_trade, symbol, side, price, qty, ts);
    }
    void on_fill(SymbolId symbol, OrderId order_id, Side side, Price price, Qty qty, Timestamp ts) override {
        PYBIND11_OVERRIDE(void, Trader, on_fill, symbol, order_id, side, price, qty, ts);
    }
};

} // namespace

PYBIND11_MODULE(lob_engine, m) {
    m.doc() = "pybind11 bindings for the C++ event-driven limit order book replay engine";

    py::enum_<Side>(m, "Side")
        .value("Buy", Side::Buy)
        .value("Sell", Side::Sell);

    py::enum_<MsgType>(m, "MsgType")
        .value("Add", MsgType::Add)
        .value("Cancel", MsgType::Cancel)
        .value("Replace", MsgType::Replace)
        .value("Execute", MsgType::Execute)
        .value("Trade", MsgType::Trade);

    py::class_<OrderBook>(m, "OrderBook")
        .def("best_bid", [](const OrderBook& b) -> py::object {
            Price p; Qty q;
            if (!b.best_bid(p, q)) return py::none();
            return py::make_tuple(p, q);
        })
        .def("best_ask", [](const OrderBook& b) -> py::object {
            Price p; Qty q;
            if (!b.best_ask(p, q)) return py::none();
            return py::make_tuple(p, q);
        })
        .def("mid_price", [](const OrderBook& b) -> py::object {
            Price bp, ap; Qty bq, aq;
            if (!b.best_bid(bp, bq) || !b.best_ask(ap, aq)) return py::none();
            return py::float_((bp + ap) / 2.0 / 10000.0);
        })
        .def("snapshot", [](const OrderBook& b, std::size_t depth) {
            std::vector<std::pair<Price, Qty>> bids, asks;
            b.snapshot(depth, bids, asks);
            return py::make_tuple(bids, asks);
        }, py::arg("depth") = 5)
        .def("bid_levels", &OrderBook::bid_levels)
        .def("ask_levels", &OrderBook::ask_levels)
        .def("order_count", &OrderBook::order_count)
        .def("total_bid_qty", &OrderBook::total_bid_qty)
        .def("total_ask_qty", &OrderBook::total_ask_qty)
        .def("symbol", &OrderBook::symbol);

    py::class_<Trader, PyTrader>(m, "Trader")
        .def(py::init<>())
        .def("on_book_update", &Trader::on_book_update)
        .def("on_trade", &Trader::on_trade)
        .def("on_fill", &Trader::on_fill);

    py::class_<ReplayEngine>(m, "ReplayEngine")
        .def(py::init<Trader*>(), py::arg("trader") = nullptr,
             py::keep_alive<1, 2>()) // engine keeps the (Python-owned) trader alive
        .def("book_for", &ReplayEngine::book_for, py::return_value_policy::reference_internal)
        .def("replay_file", [](ReplayEngine& engine, const std::string& path) {
            SymbolId symbol = 0;
            std::vector<Message> msgs = read_message_log(path, &symbol);
            py::gil_scoped_release release; // release GIL only around the pure-C++ replay,
                                             // callbacks re-acquire it automatically via PYBIND11_OVERRIDE
            return engine.replay(msgs.data(), msgs.size());
        }, py::arg("path"))
        .def("replay_files", [](ReplayEngine& engine, const std::vector<std::string>& paths) {
            std::size_t total = 0;
            for (const auto& path : paths) {
                SymbolId symbol = 0;
                std::vector<Message> msgs = read_message_log(path, &symbol);
                total += engine.replay(msgs.data(), msgs.size());
            }
            return total;
        }, py::arg("paths"));

    m.def("generate_synthetic_day", [](SymbolId symbol, double start_mid, std::uint64_t messages,
                                        double rate_hz, std::uint64_t seed) {
        GeneratorConfig cfg;
        cfg.symbol = symbol;
        cfg.start_mid = static_cast<Price>(start_mid * 10000.0 + 0.5);
        cfg.messages = messages;
        cfg.base_rate_hz = rate_hz;
        cfg.seed = seed;
        SyntheticGenerator gen(cfg);
        GeneratedDay day = gen.generate_day();
        return py::make_tuple(day.messages.size(), day.ending_mid / 10000.0);
    }, py::arg("symbol") = 1, py::arg("start_mid") = 100.0, py::arg("messages") = 50000,
       py::arg("rate_hz") = 400.0, py::arg("seed") = 42,
       "Generate a day of synthetic data and discard it -- convenience for quick Python-side smoke tests. "
       "Use engine/gen_data (the CLI tool) to actually write dataset files.");
}
