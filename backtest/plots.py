"""Matplotlib plots for the backtest report."""

from __future__ import annotations

import os

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt


def _day_axis(ts_ns, day_span_ns):
    return [t / day_span_ns for t in ts_ns]


def plot_equity_curves(results: dict, day_span_ns: int, out_path: str) -> None:
    fig, ax = plt.subplots(figsize=(10, 5))
    for label, result in results.items():
        curve = result.equity_curve
        x = _day_axis(curve["ts"].tolist(), day_span_ns)
        ax.plot(x, curve["equity"], label=label, linewidth=1)
    ax.set_xlabel("Trading day")
    ax.set_ylabel("Equity (mark-to-market PnL, $)")
    ax.set_title("Equity curve: baseline vs. adverse-selection-filtered")
    ax.legend()
    ax.grid(alpha=0.3)
    fig.tight_layout()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    fig.savefig(out_path, dpi=120)
    plt.close(fig)


def plot_inventory(results: dict, day_span_ns: int, out_path: str) -> None:
    fig, ax = plt.subplots(figsize=(10, 4))
    for label, result in results.items():
        curve = result.equity_curve
        x = _day_axis(curve["ts"].tolist(), day_span_ns)
        ax.plot(x, curve["inventory"], label=label, linewidth=1)
    ax.axhline(0, color="black", linewidth=0.5)
    ax.set_xlabel("Trading day")
    ax.set_ylabel("Inventory (shares)")
    ax.set_title("Inventory over time")
    ax.legend()
    ax.grid(alpha=0.3)
    fig.tight_layout()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    fig.savefig(out_path, dpi=120)
    plt.close(fig)


def plot_drawdown(results: dict, day_span_ns: int, out_path: str) -> None:
    fig, ax = plt.subplots(figsize=(10, 4))
    for label, result in results.items():
        curve = result.equity_curve
        running_max = curve["equity"].cummax()
        drawdown = curve["equity"] - running_max
        x = _day_axis(curve["ts"].tolist(), day_span_ns)
        ax.fill_between(x, drawdown, 0, alpha=0.4, label=label)
    ax.set_xlabel("Trading day")
    ax.set_ylabel("Drawdown ($)")
    ax.set_title("Drawdown from running peak equity")
    ax.legend()
    ax.grid(alpha=0.3)
    fig.tight_layout()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    fig.savefig(out_path, dpi=120)
    plt.close(fig)
