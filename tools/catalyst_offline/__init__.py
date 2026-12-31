"""Offline Catalyst Skate 2 tooling: navigation logic, telemetry, gates.

Nothing in this package launches the game, sends input, or captures the
screen. Live Skate 2 testing is stopped (Seth, 2026-12-30) and the
autonomous route is not validated; see docs/CATALYST_AUTONOMOUS_NAVIGATION.md.
"""
from .gates import GateReport, evaluate_comparison, evaluate_run
from .screen_state import (
    NavigationMachine,
    Observation,
    ScreenState,
    manifest_digest,
    replay,
    validate_template_manifest,
)
from .telemetry_percentiles import analyze_file, compare, summarize

__all__ = [
    "GateReport",
    "NavigationMachine",
    "Observation",
    "ScreenState",
    "analyze_file",
    "compare",
    "evaluate_comparison",
    "evaluate_run",
    "manifest_digest",
    "replay",
    "summarize",
    "validate_template_manifest",
]
