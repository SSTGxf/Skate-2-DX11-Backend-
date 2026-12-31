"""Correctness gates: decide whether a Catalyst Skate 2 run may be compared.

A run that fails any gate is classified ``invalid`` with named reasons and
must not be quoted as a performance result, however good its numbers look.
This encodes the 2026-12-30 lessons: blind inputs after process death,
skating keys scrolling a menu, and timing that started before confirmed
gameplay all invalidate a run. A manual gameplay screenshot is not Catalyst
validation, so ``evidence_source`` must be the autonomous driver itself.

Offline only: gates evaluate recorded evidence dicts, they run nothing.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Optional

from .screen_state import ScreenState

REQUIRED_STATE_ORDER = [
    ScreenState.PRESS_START.value,
    ScreenState.MAIN_MENU.value,
    ScreenState.LOADING.value,
    ScreenState.GAMEPLAY.value,
]

MIN_FRAMES_DEFAULT = 1800  # ~30 s at 60 guest fps; below this tails are noise
MIN_GAMEPLAY_SECONDS_DEFAULT = 60.0


@dataclass
class GateReport:
    classification: str  # "valid_for_comparison" or "invalid"
    failures: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)

    @property
    def valid(self) -> bool:
        return self.classification == "valid_for_comparison"


def evaluate_run(evidence: dict,
                 min_frames: int = MIN_FRAMES_DEFAULT,
                 min_gameplay_seconds: float = MIN_GAMEPLAY_SECONDS_DEFAULT) -> GateReport:
    """Evaluate one run's evidence.

    Expected keys (all recorded by the future live driver):
      evidence_source: "autonomous_driver" (anything else fails)
      process_alive_throughout: bool
      state_history: [state names in entry order, e.g. from NavigationMachine]
      abort_reason: str or None
      inputs: [{"state": name, "action": str, "at_seconds": float}, ...]
      timing_started_at_seconds: float or None
      gameplay_confirmed_at_seconds: float or None
      gameplay_seconds: float (timed window length)
      frames_in_window: int
      config: {"backend": str, "adapter": str, "optimizations": str,
               "render_scale": number, "frame_rate_mode": str,
               "template_manifest_sha256": 64-hex str}
      focused_throughout: bool
    """
    failures: list[str] = []
    warnings: list[str] = []

    if evidence.get("evidence_source") != "autonomous_driver":
        failures.append("evidence_not_from_autonomous_driver")
    if evidence.get("process_alive_throughout") is not True:
        failures.append("process_not_alive_throughout")
    if evidence.get("abort_reason"):
        failures.append(f"navigation_aborted:{evidence['abort_reason']}")
    if evidence.get("focused_throughout") is not True:
        failures.append("window_not_focused_throughout")

    history = evidence.get("state_history") or []
    if history != REQUIRED_STATE_ORDER:
        failures.append(f"state_history_not_required_order:{history}")

    gameplay_at: Optional[float] = evidence.get("gameplay_confirmed_at_seconds")
    timing_at: Optional[float] = evidence.get("timing_started_at_seconds")
    if gameplay_at is None:
        failures.append("gameplay_never_confirmed")
    elif timing_at is None or timing_at < gameplay_at:
        failures.append("timing_started_before_gameplay_confirmed")

    for entry in evidence.get("inputs") or []:
        state, action = entry.get("state"), entry.get("action")
        if state in (ScreenState.UNKNOWN.value, ScreenState.LOADING.value,
                     ScreenState.ABORTED.value):
            failures.append(f"input_in_forbidden_state:{state}:{action}")
        elif action == "skating_input" and state != ScreenState.GAMEPLAY.value:
            failures.append(f"skating_input_outside_gameplay:{state}")
        elif state == ScreenState.MAIN_MENU.value and action != "select_continue_career":
            failures.append(f"unexpected_menu_input:{action}")
        elif state == ScreenState.PRESS_START.value and action != "press_start":
            failures.append(f"unexpected_press_start_input:{action}")

    frames = evidence.get("frames_in_window")
    if not isinstance(frames, int) or frames < min_frames:
        failures.append(f"too_few_frames_in_window:{frames}<{min_frames}")
    seconds = evidence.get("gameplay_seconds")
    if not isinstance(seconds, (int, float)) or seconds < min_gameplay_seconds:
        failures.append(f"gameplay_window_too_short:{seconds}<{min_gameplay_seconds}")

    config = evidence.get("config") or {}
    for key in ("backend", "adapter", "optimizations", "render_scale",
                "frame_rate_mode", "template_manifest_sha256"):
        if config.get(key) in (None, ""):
            failures.append(f"config_missing:{key}")
    digest = str(config.get("template_manifest_sha256", ""))
    if digest and (len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest)):
        failures.append("config_template_manifest_sha256_not_64_hex")

    if evidence.get("first_run_after_driver_change"):
        warnings.append("first_run_after_driver_change_shader_compile_contamination")

    return GateReport(
        classification="invalid" if failures else "valid_for_comparison",
        failures=failures,
        warnings=warnings,
    )


def evaluate_comparison(runs: list[dict], **kwargs) -> GateReport:
    """Gate a set of runs meant to be compared with each other.

    Beyond per-run gates: at least 3 runs per setting (docs/BENCHMARKING.md),
    and every run must share backend/adapter/scale/frame-rate mode/template
    manifest, with ``optimizations`` the only allowed difference.
    """
    failures: list[str] = []
    warnings: list[str] = []
    if len(runs) < 3:
        failures.append(f"fewer_than_3_runs:{len(runs)}")
    for i, run in enumerate(runs):
        report = evaluate_run(run, **kwargs)
        failures.extend(f"run{i}:{f}" for f in report.failures)
        warnings.extend(f"run{i}:{w}" for w in report.warnings)
    if runs:
        reference = runs[0].get("config") or {}
        for i, run in enumerate(runs[1:], start=1):
            config = run.get("config") or {}
            for key in ("backend", "adapter", "render_scale", "frame_rate_mode",
                        "template_manifest_sha256"):
                if config.get(key) != reference.get(key):
                    failures.append(f"run{i}:config_differs:{key}")
    return GateReport(
        classification="invalid" if failures else "valid_for_comparison",
        failures=failures,
        warnings=warnings,
    )
