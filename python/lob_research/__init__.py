"""Python research layer for the C++ LOB replay engine.

This package never reimplements matching logic -- every call into
:mod:`lob_engine` (the pybind11 extension built from ``/bindings``) drives
the real C++ order book. This module only adds Python-side conveniences:
locating the compiled extension, recording engine callbacks into pandas
DataFrames, and small helpers for loading a multi-day dataset.
"""

from __future__ import annotations

import glob
import os
import sys


def _ensure_extension_importable() -> None:
    """Make `import lob_engine` work without a separate `pip install -e`.

    The extension is a CMake build product (`bindings/lob_bindings.cpp` ->
    `build/python_ext/lob_engine*.pyd`). We add that directory to
    `sys.path` (once) if the module isn't already importable, so scripts can
    just `import lob_research` from anywhere in the repo after `cmake --build`.
    """
    try:
        import lob_engine  # noqa: F401
        return
    except ImportError:
        pass

    here = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.abspath(os.path.join(here, "..", ".."))
    candidates = [
        os.path.join(repo_root, "build", "python_ext"),
    ]
    for c in candidates:
        if os.path.isdir(c) and c not in sys.path:
            sys.path.insert(0, c)

    import lob_engine  # noqa: F401  (raises with a clear message if still missing)


_ensure_extension_importable()

import lob_engine  # noqa: E402
from lob_engine import MsgType, ReplayEngine, Side, Trader  # noqa: E402,F401

from lob_research.recorder import BookRecorder  # noqa: E402
from lob_research.multi_trader import MultiTrader  # noqa: E402

__all__ = [
    "lob_engine",
    "Side",
    "MsgType",
    "Trader",
    "ReplayEngine",
    "BookRecorder",
    "MultiTrader",
    "dataset_files",
]


def dataset_files(data_dir: str, days: int | None = None) -> list[str]:
    """Return sorted `day_NNN.bin` paths under `data_dir`, optionally capped to `days`."""
    paths = sorted(glob.glob(os.path.join(data_dir, "day_*.bin")))
    if days is not None:
        paths = paths[:days]
    return paths
