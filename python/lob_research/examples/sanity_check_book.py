"""Book reconstruction sanity checks (a script version of a notebook).

Replays one day of (synthetic) data through the C++ engine, records the
resulting book/trade/fill stream into pandas DataFrames via BookRecorder,
and checks the two invariants called out in the project spec:

  1. bid < ask always holds (the reconstructed book is never crossed)
  2. volume conservation on trades: every Execute produces exactly one
     fill of the same size as its trade print, so cumulative filled qty
     from `on_fill` must never exceed cumulative traded qty from
     `on_trade` (trades can additionally include zero-fill "dark" prints).

Usage:
    python -m lob_research.examples.sanity_check_book --data-dir ../data --day 0
"""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from lob_research import ReplayEngine, BookRecorder, dataset_files  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data-dir", default=os.path.join(os.path.dirname(__file__), "..", "..", "..", "data"))
    ap.add_argument("--day", type=int, default=0)
    ap.add_argument("--snapshot-every-n", type=int, default=1)
    args = ap.parse_args()

    files = dataset_files(args.data_dir)
    if not files:
        print(f"No day_*.bin files found under {args.data_dir}; run engine/gen_data first.")
        return 1
    path = files[args.day]
    print(f"Replaying {path} ...")

    recorder = BookRecorder(snapshot_every_n=args.snapshot_every_n)
    engine = ReplayEngine(recorder)
    n = engine.replay_file(path)
    print(f"Replayed {n} messages.")

    frames = recorder.to_frames()
    book, trades, fills = frames["book"], frames["trades"], frames["fills"]

    # --- Invariant 1: never crossed ---
    both = book.dropna(subset=["bid_price", "ask_price"])
    crossed = both[both["bid_price"] >= both["ask_price"]]
    print(f"Book snapshots with both sides present: {len(both)}; crossed: {len(crossed)}")
    assert crossed.empty, "found bid >= ask -- book reconstruction invariant violated"

    # --- Invariant 2: volume conservation ---
    total_fill_qty = fills["qty"].sum() if not fills.empty else 0
    total_trade_qty = trades["qty"].sum() if not trades.empty else 0
    print(f"Total fill qty: {total_fill_qty}, total trade qty: {total_trade_qty}")
    assert total_fill_qty <= total_trade_qty, "fills exceeded trades -- volume conservation violated"

    print("All sanity checks passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
