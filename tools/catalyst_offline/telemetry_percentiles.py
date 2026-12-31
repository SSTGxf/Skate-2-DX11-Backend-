"""Offline telemetry percentile analysis for guest frame-time captures.

Reads the same ReXGlue frame-counter CSV shape as
``scripts/analyze_frame_times.py`` (``frame_time_us`` column) and reports
distribution statistics only. It makes no performance claim: numbers are
guest XE_SWAP intervals from whatever window the caller selected, and the
caller is responsible for excluding menus, loading, replay, and unfocused
periods (see docs/BENCHMARKING.md). Classification of whether a capture may
be compared at all lives in ``gates.py``.

Usage:
    python tools/catalyst_offline/telemetry_percentiles.py capture.csv
    python tools/catalyst_offline/telemetry_percentiles.py a.csv b.csv --compare
"""
from __future__ import annotations

import argparse
import csv
import io
import json
import math
import statistics
import sys
from pathlib import Path
from typing import Iterable, Optional, Sequence

PERCENTILES = (50, 90, 95, 99, 99.9)


def percentile(sorted_values: Sequence[float], fraction: float) -> float:
    """Linear-interpolation percentile of pre-sorted values, fraction in [0,1]."""
    if not sorted_values:
        raise ValueError("percentile of empty sequence")
    if not 0.0 <= fraction <= 1.0:
        raise ValueError("fraction must be in [0, 1]")
    position = (len(sorted_values) - 1) * fraction
    lower = int(position)
    upper = min(lower + 1, len(sorted_values) - 1)
    return sorted_values[lower] + (sorted_values[upper] - sorted_values[lower]) * (
        position - lower
    )


def slowest_fraction_mean(sorted_values: Sequence[float], fraction: float) -> float:
    """Mean of the slowest ``fraction`` of frames (the 1% / 0.1% low basis).

    This is not a percentile: it averages the tail, matching the definition
    in docs/BENCHMARKING.md. At least one frame is always included.
    """
    if not sorted_values:
        raise ValueError("empty sequence")
    count = max(1, math.ceil(len(sorted_values) * fraction))
    return statistics.fmean(sorted_values[-count:])


def summarize(frame_ms: Iterable[float]) -> dict:
    values = sorted(v for v in frame_ms if v > 0)
    if not values:
        raise ValueError("no positive frame intervals")
    total = sum(values)
    result = {
        "frames": len(values),
        "included_seconds": total / 1000.0,
        # Guest swap cadence of the selected window, not a display FPS claim.
        "effective_guest_swap_fps": len(values) * 1000.0 / total,
        "frame_ms": {
            "mean": statistics.fmean(values),
            "stdev": statistics.pstdev(values) if len(values) > 1 else 0.0,
            "minimum": values[0],
            "maximum": values[-1],
        },
        "percentiles_ms": {
            f"p{p:g}": percentile(values, p / 100.0) for p in PERCENTILES
        },
        "slowest_tail_mean_ms": {
            "slowest_1pct": slowest_fraction_mean(values, 0.01),
            "slowest_0_1pct": slowest_fraction_mean(values, 0.001),
        },
        "frames_over_ms": {
            str(limit): sum(1 for v in values if v > limit)
            for limit in (16.7, 33.3, 50.0, 100.0)
        },
    }
    # Equivalent cadence of the tail means, labelled as derived, not measured.
    result["slowest_tail_equivalent_fps"] = {
        k: 1000.0 / v for k, v in result["slowest_tail_mean_ms"].items()
    }
    return result


def read_frame_ms(path: Path, start_seconds: float = 0.0,
                  end_seconds: Optional[float] = None) -> tuple[list[float], bool]:
    """Return (frame ms wholly inside the window, incomplete_tail_discarded)."""
    snapshot = path.read_text(encoding="utf-8-sig")
    incomplete_tail = bool(snapshot and not snapshot.endswith("\n"))
    if incomplete_tail:
        snapshot = snapshot[: snapshot.rfind("\n") + 1]
    frames: list[float] = []
    elapsed = 0.0
    with io.StringIO(snapshot) as source:
        reader = csv.DictReader(source)
        if not reader.fieldnames or "frame_time_us" not in reader.fieldnames:
            raise ValueError(f"{path}: not a ReXGlue frame counter CSV")
        for row in reader:
            duration_us = int(row["frame_time_us"])
            if duration_us <= 0:
                continue
            interval_start = elapsed
            elapsed += duration_us / 1_000_000
            if interval_start < start_seconds:
                continue
            if end_seconds is not None and elapsed > end_seconds:
                continue
            frames.append(duration_us / 1000.0)
    if not frames:
        raise ValueError(f"{path}: no positive complete frame intervals in window")
    return frames, incomplete_tail


def analyze_file(path: Path, start_seconds: float = 0.0,
                 end_seconds: Optional[float] = None) -> dict:
    frames, incomplete_tail = read_frame_ms(path, start_seconds, end_seconds)
    result = summarize(frames)
    result.update({
        "source": str(path),
        "measurement": "Guest XE_SWAP intervals; not display presentation or pure GPU time",
        "selection_seconds": {"start": start_seconds, "end": end_seconds},
        "incomplete_tail_discarded": incomplete_tail,
        "limits": "Exclude menus, loading, replay, and unfocused periods before "
                  "comparing. A single run is not a result; see docs/BENCHMARKING.md.",
    })
    return result


def compare(a: dict, b: dict) -> dict:
    """Delta of b relative to a, with the run-to-run caveat attached.

    A difference smaller than the spread between repeated runs of the same
    setting is not a result; this function cannot know that spread from two
    files, so it reports deltas and says so instead of declaring a winner.
    """
    def delta(key_path: tuple[str, ...]) -> dict:
        va, vb = a, b
        for key in key_path:
            va, vb = va[key], vb[key]
        return {"a": va, "b": vb, "delta": vb - va,
                "delta_percent": (vb - va) / va * 100.0 if va else None}

    return {
        "a_source": a["source"],
        "b_source": b["source"],
        "mean_frame_ms": delta(("frame_ms", "mean")),
        "p50_ms": delta(("percentiles_ms", "p50")),
        "p99_ms": delta(("percentiles_ms", "p99")),
        "slowest_1pct_ms": delta(("slowest_tail_mean_ms", "slowest_1pct")),
        "verdict": "none: deltas only. Repeat each setting at least 3 times, "
                   "alternating, before calling a difference a result.",
    }


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_paths", nargs="+", type=Path)
    parser.add_argument("--start-seconds", type=float, default=0.0)
    parser.add_argument("--end-seconds", type=float)
    parser.add_argument("--compare", action="store_true",
                        help="with exactly two files, also report b-vs-a deltas")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args(argv)
    if args.start_seconds < 0 or (
        args.end_seconds is not None and args.end_seconds <= args.start_seconds
    ):
        parser.error("choose a nonnegative start and an end greater than start")
    if args.compare and len(args.csv_paths) != 2:
        parser.error("--compare needs exactly two files")
    try:
        results = [analyze_file(p, args.start_seconds, args.end_seconds)
                   for p in args.csv_paths]
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    payload: dict = {"runs": results}
    if args.compare:
        payload["comparison"] = compare(results[0], results[1])
    text = json.dumps(payload, indent=2) + "\n"
    if args.output:
        args.output.write_text(text, encoding="utf-8")
    print(text, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
