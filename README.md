# Event-Driven Limit Order Book Market-Making Simulator

A C++ event-driven limit order book (LOB) replay engine, paired with a
Python research layer, an Avellaneda-Stoikov inventory-aware market-making
strategy with an adverse-selection filter, and a 60-day backtester.

```
/engine        C++ order book + replay engine + synthetic data generator + benchmark
/bindings      pybind11 bindings (lob_engine extension module)
/python        Python research layer (lob_research package)
/strategy      Avellaneda-Stoikov strategy + adverse-selection filter
/backtest      backtest runner + metrics + report generation
/data          60-day synthetic dataset (generated, see "Data" below)
/benchmarks    throughput benchmark results
/tests         C++ (GoogleTest) and Python (pytest) tests
```

## Results summary

| Requirement | Result |
|---|---|
| >400k msg/s single-core replay throughput | **~19.4M msg/s average** (48x target) -- see [`benchmarks/results.md`](benchmarks/results.md) |
| Price-time priority book reconstruction from Add/Cancel/Replace/Execute | Implemented, unit-tested -- see [`tests/cpp/test_order_book.cpp`](tests/cpp/test_order_book.cpp) |
| Python drives strategies against the C++ engine via bindings | pybind11 `Trader` trampoline, no matching logic reimplemented in Python |
| Avellaneda-Stoikov strategy + adverse-selection filter | Implemented -- see [`strategy/`](strategy) |
| 60-day backtest with Sharpe/drawdown/fill ratio/quote-to-trade ratio | [`backtest/report/report.md`](backtest/report/report.md) |
| Adverse-selection filter reduces toxic fills by "roughly a third" | **Measured 13.1% reduction, not ~33%** -- see the honest caveat in the report and "Strategy" below |

Every number above is reproduced by the commands in "Reproducing the results."

## Data

**No real NASDAQ TotalView-ITCH sample data was used or accessible in this
environment.** All tick data (`/data`) is synthetic, produced by
[`engine/gen_data`](engine/src/gen_data_main.cpp) using the generator in
[`engine/include/lob/synthetic_generator.hpp`](engine/include/lob/synthetic_generator.hpp).
This is stated explicitly per the project brief's requirement to honestly
label benchmark/backtest numbers when synthetic data is used.

The generator produces a Poisson-arrival stream of Add/Cancel/Replace/Execute
messages with:
- a realistic book shape (order placement exponentially distributed in
  distance from mid, never self-crossing),
- log-normal order sizes rounded to a lot size,
- an overall event-rate "burst" mechanism (temporary higher-intensity
  periods, e.g. simulating open/close/news volume spikes),
- short-term aggressor-side persistence (trade-sign autocorrelation, a
  documented stylized fact of real order flow), and
- **directional bursts**: short (2s), wall-clock-timed episodes where the
  aggressor side is strongly (85%) biased toward one direction, added
  specifically so the adverse-selection filter has *something* short-horizon
  and detectable to act on (see "Strategy" below for why this was necessary
  and still wasn't enough to hit the spec's aspirational target).

Two different message rates are used for two different purposes:
- **Benchmark** (`lob_benchmark`): a dense, purely in-memory stream (no
  disk I/O in the timed region) sized to get a stable throughput reading.
  This measures engine compute throughput, not disk I/O.
- **60-day backtest dataset** (`/data`): a lower, more realistic rate
  (400 events/sec baseline, 50,000 messages/day) sized to keep 60 days of
  data manageable (~3.8M messages total, ~180MB). Because of this rate, one
  generated "day" spans about **70 seconds of wall-clock time** in its
  timestamps, not a literal 6.5-hour session -- the strategy's
  `trading_day_seconds` config is set to match this (see `strategy/config.py`),
  not a real trading-day length. This is a compressed/illustrative session,
  documented here so nobody mistakes the "day" timestamps for real trading
  hours.

Message format: a 48-byte fixed-width POD struct (`lob::Message`), documented
in [`engine/include/lob/messages.hpp`](engine/include/lob/messages.hpp).

## Architecture

### C++ core engine (`/engine`)
- **Order book** ([`order_book.hpp`](engine/include/lob/order_book.hpp)):
  price-time priority book. Orders live in a preallocated pool reused via a
  free list (zero heap allocation per order on the hot path); price levels
  are kept in `std::map` (bids descending, asks ascending) with an
  intrusive doubly-linked list per level for O(1) FIFO maintenance.
- **Replay engine** ([`replay_engine.hpp`](engine/include/lob/replay_engine.hpp)):
  single-threaded, deterministic replay of a message log into the book,
  firing `on_book_update` / `on_trade` / `on_fill` callbacks on a pluggable
  `Trader` interface.
- **Synthetic data generator** and **gen_data** CLI: see "Data" above.
- **Benchmark harness** ([`benchmark_main.cpp`](engine/src/benchmark_main.cpp)):
  times the replay loop with a no-op trader, pinned to a single core.

### Python bindings and research layer (`/bindings`, `/python`)
- `bindings/lob_bindings.cpp`: pybind11 module (`lob_engine`) exposing
  `OrderBook`, `ReplayEngine`, and a `Trader` base class with a trampoline
  so Python subclasses can override the callbacks. No matching logic is
  reimplemented in Python -- `ReplayEngine.replay_file()` reads a day file
  and drives the same C++ `OrderBook`/dispatch code the benchmark uses.
- `python/lob_research`: a `BookRecorder` Trader that turns replay callbacks
  into pandas DataFrames (book/trades/fills), a `MultiTrader` fan-out
  wrapper, and dataset helpers. See
  [`python/lob_research/examples/sanity_check_book.py`](python/lob_research/examples/sanity_check_book.py)
  for the book-reconstruction sanity checks (bid < ask always; volume
  conservation on trades) required by the spec.

### Strategy (`/strategy`)
- [`avellaneda_stoikov.py`](strategy/avellaneda_stoikov.py): the
  Avellaneda & Stoikov (2008) reservation-price/optimal-spread quoting
  model, with configurable γ (risk aversion), κ (order-arrival intensity
  decay), a realized-volatility σ estimate (rolling window, with a
  configurable fallback), and an inventory limit.
- **Fill simulation**: the engine only replays *historical* messages -- it
  has no live order-entry path for a strategy's own resting orders. Fills
  are simulated by "touch": a resting quote is filled when the historical
  tape prints a trade at or through its price. This is a standard,
  documented simplification for backtesting passive quoting strategies. It
  does not model queue position, so it's optimistic about fill probability
  at a shared price level -- both the baseline and filtered runs use the
  same fill model, so this doesn't bias the before/after comparison, but it
  does mean absolute fill counts/ratios shouldn't be read as "this is what
  a live market maker would achieve."
- [`adverse_selection_filter.py`](strategy/adverse_selection_filter.py): a
  documented, rule-based (not ML) toxic-fill classifier combining three
  backward-looking signals -- order-flow imbalance, short-term price
  momentum, and a consecutive-same-side-fill streak -- combined with OR.
  Thresholds are configurable in `strategy/config.py`.

#### Adverse-selection filter calibration

The spec's target was a **~1/3 reduction** in toxic fills. The measured
result in the current report is **13.1%**. This was arrived at honestly,
not by search-and-report: substantial diagnostic work (correlating the
filter's real-time signals against the actual subsequent price move, per
fill, using Pearson correlation and precision/recall against an ex-post
"markout" label) found that order-flow imbalance and momentum, computed
over a trailing window of trades, have essentially **no** predictive power
(r ≈ 0.0005 initially) against this synthetic tape's default random-walk
order flow. Adding aggressor-side persistence and then dedicated short
directional bursts to the generator (see "Data") raised that to a still-weak
r ≈ 0.03-0.04. Of the filter's three signals, only the third --
consecutive-same-side-fill streak, which uses the strategy's *own* fill
history rather than ambient market signals -- carries real, measurable
predictive power; imbalance/momentum contribute negligibly on top of it
(confirmed by disabling the streak signal alone, which drops the measured
reduction to ~0%).

**Toxic-fill label** (ex-post, used only for reporting/evaluation, never by
the filter itself): a fill is toxic if the mid price 3 seconds later moved
against the filled side by more than 2 ticks --
see [`backtest/metrics.py`](backtest/metrics.py) `toxic_fill_rate` /
`_ex_post_toxic_flags`.

This is reported as a known limitation rather than adjusted to hit a target
number. Closing the gap to "roughly a third" would need either a more
strongly informed-flow-driven synthetic generator or a richer classifier
than this three-signal heuristic; both are out of scope here.

### Backtester (`/backtest`)
- [`run_backtest.py`](backtest/run_backtest.py): replays the full 60-day
  dataset once through a `MultiTrader` fanning out to two strategy
  instances (filter on/off) sharing the same historical tape and fill
  model, so the only difference between the two runs is whether the filter
  is allowed to reject a candidate fill.
- [`metrics.py`](backtest/metrics.py): Sharpe ratio (annualized, **risk-free
  rate assumed 0**, computed on daily mark-to-market PnL -- see module
  docstring for why PnL rather than a capital-normalized return is used for
  a market maker), max drawdown (dollar and % of peak), fill ratio, quote-
  to-trade ratio, and the ex-post toxic-fill rate.
- [`plots.py`](backtest/plots.py): equity curve, inventory over time, and
  drawdown charts (matplotlib).

## Tech stack

C++17 (built and tested here with **MinGW-w64 g++ 13.2**, CMake + Ninja --
no MSVC available in this environment; `-static-libgcc -static-libstdc++
-static` is used so the pybind11 extension doesn't depend on MinGW runtime
DLLs being on `PATH`, which Python 3.8+'s DLL search hardening ignores
anyway). pybind11. Python 3.14, numpy/pandas/matplotlib. GoogleTest
(fetched via CMake `FetchContent`) for C++ tests, pytest for Python tests.

## Building

Requires a C++17 compiler, CMake, and a Python 3.9+ with `pybind11`
installed (a virtualenv is recommended and was used to build this):

```sh
python -m venv .venv
.venv/Scripts/python -m pip install pybind11 numpy pandas matplotlib pytest   # Windows
# .venv/bin/python -m pip install pybind11 numpy pandas matplotlib pytest    # macOS/Linux

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$(.venv/Scripts/python -c 'import pybind11; print(pybind11.get_cmake_dir())')" \
  -DPython3_EXECUTABLE="$(pwd)/.venv/Scripts/python.exe"
cmake --build build -j
```

This builds `engine/gen_data`, `engine/lob_benchmark`, `tests/cpp/lob_tests`,
and the `lob_engine` pybind11 extension (into `build/python_ext`, which
`lob_research` finds automatically).

## Reproducing the results

**C++ unit tests** (order book correctness, replay engine, generator
invariants):
```sh
./build/tests/cpp/lob_tests
```

**Python tests** (bindings, strategy, adverse-selection filter):
```sh
.venv/Scripts/python -m pytest
```

**Throughput benchmark** (writes `benchmarks/results.md`; run from repo root):
```sh
./build/engine/lob_benchmark --messages 5000000 --trials 5
```

**Generate the 60-day dataset** (writes `data/day_000.bin` .. `day_059.bin`,
~180MB total; run from repo root):
```sh
./build/engine/gen_data --out-dir data --days 60 --messages-per-day 50000 --symbol 1
```

**Run the 60-day backtest** (writes `backtest/report/report.md` + plots;
takes a few minutes -- most of the cost is Python callback overhead per
message, not the C++ engine):
```sh
.venv/Scripts/python backtest/run_backtest.py --data-dir data --out-dir backtest/report
```

**Book-reconstruction sanity checks** (bid < ask always, volume
conservation):
```sh
PYTHONPATH=python .venv/Scripts/python -m lob_research.examples.sanity_check_book --data-dir data --day 0
```

## Testing notes

- `lob_engine` (the compiled extension) is located by `lob_research` at
  import time via a relative path into `build/python_ext` -- no `pip
  install -e` step is required, just build first.
- `pytest.ini` sets `pythonpath = . python build/python_ext` so `strategy`,
  `backtest`, `lob_research`, and `lob_engine` are all importable from the
  repo root without extra environment setup.
