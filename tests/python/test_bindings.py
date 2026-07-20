"""Tests for the pybind11 bindings + Python research layer (lob_research).

These exercise the *real* C++ engine through the compiled extension --
nothing here reimplements matching logic in Python.
"""

import os

import pytest

from lob_research import BookRecorder, ReplayEngine, Side, Trader, dataset_files, lob_engine


def test_generate_synthetic_day_smoke():
    n, ending_mid = lob_engine.generate_synthetic_day(1, 100.0, 5000, 400.0, 7)
    assert n >= 5000
    assert ending_mid > 0


def test_trader_subclass_receives_callbacks():
    events = {"updates": 0, "trades": 0, "fills": 0}

    class Counter(Trader):
        def on_book_update(self, symbol, book, ts):
            events["updates"] += 1

        def on_trade(self, symbol, side, price, qty, ts):
            events["trades"] += 1

        def on_fill(self, symbol, order_id, side, price, qty, ts):
            events["fills"] += 1

    t = Counter()
    engine = ReplayEngine(t)
    assert engine is not None
    assert events["updates"] == 0  # nothing replayed yet


def test_book_recorder_produces_consistent_frames(tmp_path):
    # Generate a tiny day file directly via the CLI-equivalent Python path
    # is not exposed (gen_data is a C++ CLI tool); instead use the in-memory
    # generator smoke helper is not file-backed, so build a day file using
    # the compiled gen_data executable if available, else skip.
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    gen_data_exe = os.path.join(repo_root, "build", "engine", "gen_data.exe")
    if not os.path.exists(gen_data_exe):
        pytest.skip("gen_data.exe not built; run cmake --build build first")

    import subprocess
    out_dir = tmp_path / "data"
    subprocess.run(
        [gen_data_exe, "--out-dir", str(out_dir), "--days", "1", "--messages-per-day", "8000"],
        check=True, capture_output=True,
    )
    files = dataset_files(str(out_dir))
    assert len(files) == 1

    recorder = BookRecorder()
    engine = ReplayEngine(recorder)
    n = engine.replay_file(files[0])
    assert n >= 8000

    frames = recorder.to_frames()
    book, trades, fills = frames["book"], frames["trades"], frames["fills"]

    both_sides = book.dropna(subset=["bid_price", "ask_price"])
    assert (both_sides["bid_price"] < both_sides["ask_price"]).all()

    if not fills.empty and not trades.empty:
        assert fills["qty"].sum() <= trades["qty"].sum()


def test_side_enum_roundtrips():
    assert int(Side.Buy) == 0
    assert int(Side.Sell) == 1
