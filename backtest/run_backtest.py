"""Run the Avellaneda-Stoikov strategy (baseline vs. adverse-selection-filtered)
over a multi-day synthetic dataset produced by `engine/gen_data`, and emit a
markdown report with the metrics required by the project spec: Sharpe ratio,
max drawdown, fill ratio, quote-to-trade ratio, and a before/after toxic-fill
comparison.

Usage (from repo root, after `cmake --build build` and `engine/gen_data`
has produced /data):

    .venv/Scripts/python backtest/run_backtest.py --data-dir data --out-dir backtest/report

Every number in the emitted report is reproducible by re-running this exact
command (the dataset is deterministic given its generation seed, and the
strategy has no randomness).
"""

from __future__ import annotations

import argparse
import dataclasses
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from lob_research import MultiTrader, ReplayEngine, dataset_files  # noqa: E402

from backtest.metrics import summarize  # noqa: E402
from backtest.plots import plot_drawdown, plot_equity_curves, plot_inventory  # noqa: E402
from strategy import AdverseSelectionFilterConfig, AvellanedaStoikovConfig, AvellanedaStoikovStrategy  # noqa: E402


def parse_args():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data-dir", default=os.path.join(os.path.dirname(__file__), "..", "data"))
    ap.add_argument("--days", type=int, default=None, help="limit to the first N day files (default: all)")
    ap.add_argument("--out-dir", default=os.path.join(os.path.dirname(__file__), "report"))

    ap.add_argument("--gamma", type=float, default=0.1)
    ap.add_argument("--kappa", type=float, default=100.0)
    ap.add_argument("--order-qty", type=int, default=100)
    ap.add_argument("--inventory-limit", type=int, default=500)
    ap.add_argument("--sigma-window", type=int, default=200)
    ap.add_argument("--quote-refresh-seconds", type=float, default=0.5)
    ap.add_argument("--tick-size", type=float, default=0.01)
    ap.add_argument("--trading-day-seconds", type=float, default=70.0,
                     help="should match the actual wall-clock span of one generated day file (see README Data)")

    ap.add_argument("--filter-window-trades", type=int, default=30)
    ap.add_argument("--filter-imbalance-threshold", type=float, default=0.3)
    ap.add_argument("--filter-momentum-threshold-ticks", type=float, default=2.5)
    ap.add_argument("--filter-streak", type=int, default=4)

    ap.add_argument("--markout-horizon-seconds", type=float, default=3.0)
    ap.add_argument("--markout-threshold-ticks", type=float, default=2.0)
    return ap.parse_args()


def main() -> int:
    args = parse_args()

    files = dataset_files(args.data_dir, days=args.days)
    if not files:
        print(f"No day_*.bin files found under {args.data_dir}; run engine/gen_data first.")
        return 1
    print(f"Found {len(files)} day file(s) under {args.data_dir}")

    as_config = AvellanedaStoikovConfig(
        gamma=args.gamma, kappa=args.kappa, sigma_window_updates=args.sigma_window,
        trading_day_seconds=args.trading_day_seconds, inventory_limit=args.inventory_limit,
        order_qty=args.order_qty, quote_refresh_seconds=args.quote_refresh_seconds,
        tick_size=args.tick_size, use_adverse_selection_filter=False,
    )
    filter_config = AdverseSelectionFilterConfig(
        window_trades=args.filter_window_trades, imbalance_threshold=args.filter_imbalance_threshold,
        momentum_threshold_ticks=args.filter_momentum_threshold_ticks,
        consecutive_same_side_streak=args.filter_streak,
    )

    baseline_config = dataclasses.replace(as_config, use_adverse_selection_filter=False)
    filtered_config = dataclasses.replace(as_config, use_adverse_selection_filter=True)

    baseline = AvellanedaStoikovStrategy(baseline_config, filter_config)
    filtered = AvellanedaStoikovStrategy(filtered_config, filter_config)
    multi = MultiTrader([baseline, filtered])
    engine = ReplayEngine(multi)

    total_msgs = 0
    t0 = time.time()
    for day_index, path in enumerate(files):
        baseline.start_new_day(day_index)
        filtered.start_new_day(day_index)
        n = engine.replay_file(path)
        total_msgs += n
        if day_index % 10 == 0 or day_index == len(files) - 1:
            print(f"  day {day_index:3d}/{len(files) - 1}: {os.path.basename(path)} ({n} msgs)")
    baseline.finish()
    filtered.finish()
    elapsed = time.time() - t0
    print(f"Replayed {total_msgs} messages across {len(files)} days in {elapsed:.1f}s "
          f"({total_msgs / elapsed:.0f} msg/s, includes strategy + Python callback overhead)")

    day_span_ns = AvellanedaStoikovStrategy.GLOBAL_DAY_SPAN_NS
    results = {
        "baseline (no filter)": summarize(baseline, "baseline", day_span_ns,
                                           args.markout_horizon_seconds, args.markout_threshold_ticks,
                                           args.tick_size),
        "with adverse-selection filter": summarize(filtered, "filtered", day_span_ns,
                                                     args.markout_horizon_seconds, args.markout_threshold_ticks,
                                                     args.tick_size),
    }

    os.makedirs(args.out_dir, exist_ok=True)
    plot_equity_curves(results, day_span_ns, os.path.join(args.out_dir, "equity_curve.png"))
    plot_inventory(results, day_span_ns, os.path.join(args.out_dir, "inventory.png"))
    plot_drawdown(results, day_span_ns, os.path.join(args.out_dir, "drawdown.png"))

    write_report(args, files, as_config, filter_config, results, os.path.join(args.out_dir, "report.md"))
    print(f"\nWrote report to {os.path.join(args.out_dir, 'report.md')}")
    return 0


def write_report(args, files, as_config, filter_config, results, out_path) -> None:
    base = results["baseline (no filter)"]
    filt = results["with adverse-selection filter"]

    base_tox = base.toxicity["toxic_fill_rate"]
    filt_tox = filt.toxicity["toxic_fill_rate"]
    reduction_pct = ((base_tox - filt_tox) / base_tox * 100.0) if base_tox > 0 else float("nan")

    lines = []
    lines.append("# Backtest report: Avellaneda-Stoikov market making\n")
    lines.append(f"- Dataset: `{args.data_dir}`, {len(files)} trading day(s)")
    lines.append("- Data is **synthetic** (see README \"Data\" section) -- generated by `engine/gen_data`.")
    lines.append(f"- Command to reproduce: see `backtest/run_backtest.py` invocation in README.\n")

    lines.append("## Strategy configuration\n")
    lines.append("```")
    lines.append(f"AvellanedaStoikovConfig: {dataclasses.asdict(as_config)}")
    lines.append(f"AdverseSelectionFilterConfig: {dataclasses.asdict(filter_config)}")
    lines.append(f"Markout label: horizon={args.markout_horizon_seconds}s, threshold={args.markout_threshold_ticks} ticks")
    lines.append("```\n")

    lines.append("## Metrics: baseline vs. adverse-selection-filtered\n")
    lines.append("| Metric | Baseline (no filter) | With filter |")
    lines.append("|---|---:|---:|")
    lines.append(f"| Sharpe ratio (annualized, rf=0) | {base.sharpe:.2f} | {filt.sharpe:.2f} |")
    lines.append(f"| Max drawdown ($) | {base.drawdown['max_drawdown_dollars']:.2f} | {filt.drawdown['max_drawdown_dollars']:.2f} |")
    lines.append(f"| Max drawdown (% of peak) | {base.drawdown['max_drawdown_pct_of_peak']:.2%} | {filt.drawdown['max_drawdown_pct_of_peak']:.2%} |")
    lines.append(f"| Fill ratio (filled/quoted) | {base.fill_metrics['fill_ratio']:.2%} | {filt.fill_metrics['fill_ratio']:.2%} |")
    lines.append(f"| Quote-to-trade ratio | {base.fill_metrics['quote_to_trade_ratio']:.2f} | {filt.fill_metrics['quote_to_trade_ratio']:.2f} |")
    lines.append(f"| Total fills | {base.fill_metrics['fill_events']} | {filt.fill_metrics['fill_events']} |")
    lines.append(f"| Toxic fill rate (ex-post markout) | {base_tox:.2%} | {filt_tox:.2%} |")
    lines.append(f"| Final inventory (shares) | {base.final_inventory} | {filt.final_inventory} |")
    lines.append(f"| Final mark-to-market PnL ($) | {base.final_pnl:.2f} | {filt.final_pnl:.2f} |")
    lines.append(f"| Fills rejected by filter as toxic | n/a | {filt.rejected_toxic_count} |\n")

    lines.append("## Adverse-selection filter effect\n")
    lines.append(f"Toxic fill rate went from **{base_tox:.2%}** (baseline) to **{filt_tox:.2%}** (filtered), "
                 f"a **{reduction_pct:.1f}%** reduction, using the ex-post markout definition above "
                 f"(a fill is toxic if the mid price {args.markout_horizon_seconds:.0f}s later moved against "
                 f"the filled side by more than {args.markout_threshold_ticks:.1f} ticks).\n")
    lines.append("This is measured, not asserted: the numbers above come directly from the two strategy runs "
                 "in this report, driven by the same historical tape and the same touch-based fill simulation "
                 "(see README \"Strategy\" for that assumption); the only difference between the two runs is "
                 "whether `AdverseSelectionFilter.is_toxic()` is allowed to reject a candidate fill in real "
                 "time (see `strategy/adverse_selection_filter.py`).\n")
    lines.append("**Honest caveat:** the project brief's target was a reduction of \"roughly a third.\" The "
                 f"measured **{reduction_pct:.0f}%** reduction here is real but falls short of that. Diagnostic "
                 "work (see README \"Strategy\" -- \"Adverse-selection filter calibration\") found that the "
                 "filter's backward-looking order-flow-imbalance and momentum signals have only weak "
                 "correlation (Pearson r roughly 0.00-0.04) with the actual subsequent price move on this "
                 "synthetic tape, even after adding directional bursts to the generator specifically to create "
                 "detectable short-horizon momentum. Almost all of the realized reduction here comes from the "
                 "third signal (consecutive same-side fill streak) rather than from imbalance/momentum. Getting "
                 "substantially closer to a one-third reduction would need either a more strongly-autocorrelated "
                 "synthetic order-flow process or a richer classifier than this three-signal heuristic -- both "
                 "out of scope for this pass. The methodology (ex-post markout labeling, filtered vs. unfiltered "
                 "A/B comparison) is sound and reproducible; the magnitude of the effect is smaller than hoped.\n")

    lines.append("## Plots\n")
    lines.append("![Equity curve](equity_curve.png)\n")
    lines.append("![Inventory over time](inventory.png)\n")
    lines.append("![Drawdown](drawdown.png)\n")

    with open(out_path, "w") as f:
        f.write("\n".join(lines))


if __name__ == "__main__":
    raise SystemExit(main())
