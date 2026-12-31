"""Offline screen-state navigation state machine for Catalyst Skate 2 runs.

Design (GPT closed-loop design, Project Momentum V2.2): Catalyst gameplay
benchmarking must be screen aware. It must recognize Press START, the main
menu with Continue Career highlighted, loading, and confirmed gameplay before
any skating input or timing. Blind timed inputs are forbidden: on
2026-12-30 a campaign kept sending inputs after the game crashed
(0xC0000409) and, on another run, skating keys scrolled the menu instead of
selecting Continue Career. Seth stopped all Skate 2 tests; the autonomous
route is NOT validated. This module is offline logic only: it launches
nothing, sends no input, and captures no screen. A future live driver feeds
it observations from a template matcher and asks it what, if anything, is
permitted.

Rules enforced here:
- A state is entered only after ``min_confirmations`` consecutive
  observations at or above the confidence threshold. One frame never counts.
- Inputs are permitted only in states that explicitly allow them, and
  skating inputs plus timing only in confirmed GAMEPLAY.
- Process death, an unexpected state, or a state timeout moves the machine
  to a terminal ABORTED state that permits no input ever again.
- Unknown / low-confidence observations never advance the machine; they
  reset the confirmation streak.
"""
from __future__ import annotations

import hashlib
import json
import re
from dataclasses import dataclass, field
from enum import Enum
from typing import Iterable, Optional, Protocol


class ScreenState(Enum):
    UNKNOWN = "unknown"
    PRESS_START = "press_start"
    MAIN_MENU = "main_menu"  # Continue Career must be the highlighted item
    LOADING = "loading"
    GAMEPLAY = "gameplay"
    ABORTED = "aborted"


# Legal forward transitions. Anything else is treated as a navigation
# failure, not something to push through with more input.
ALLOWED_TRANSITIONS: dict[ScreenState, frozenset[ScreenState]] = {
    ScreenState.UNKNOWN: frozenset({ScreenState.PRESS_START}),
    ScreenState.PRESS_START: frozenset({ScreenState.MAIN_MENU}),
    ScreenState.MAIN_MENU: frozenset({ScreenState.LOADING}),
    ScreenState.LOADING: frozenset({ScreenState.GAMEPLAY}),
    ScreenState.GAMEPLAY: frozenset(),  # terminal for navigation purposes
    ScreenState.ABORTED: frozenset(),
}

# The single navigation action each state may request, once confirmed.
# GAMEPLAY permits skating inputs and timing; every earlier state permits
# at most its one navigation action. UNKNOWN and ABORTED permit nothing.
NAVIGATION_ACTION: dict[ScreenState, Optional[str]] = {
    ScreenState.UNKNOWN: None,
    ScreenState.PRESS_START: "press_start",
    ScreenState.MAIN_MENU: "select_continue_career",
    ScreenState.LOADING: None,  # wait only; input during loading is forbidden
    ScreenState.GAMEPLAY: "skating_input",
    ScreenState.ABORTED: None,
}

DEFAULT_TIMEOUTS_S: dict[ScreenState, float] = {
    ScreenState.UNKNOWN: 60.0,
    ScreenState.PRESS_START: 30.0,
    ScreenState.MAIN_MENU: 30.0,
    ScreenState.LOADING: 180.0,
    ScreenState.GAMEPLAY: float("inf"),
    ScreenState.ABORTED: float("inf"),
}


@dataclass(frozen=True)
class Observation:
    """One classifier result for one captured frame."""

    state: ScreenState
    confidence: float  # 0..1 from the template matcher
    at_seconds: float  # monotonic clock of the driver
    process_alive: bool = True
    # For MAIN_MENU the matcher must also report which item is highlighted;
    # a menu frame without Continue Career highlighted is not MAIN_MENU.
    highlighted_item: Optional[str] = None

    def __post_init__(self) -> None:
        if not 0.0 <= self.confidence <= 1.0:
            raise ValueError("confidence must be in [0, 1]")


class TemplateMatcher(Protocol):
    """Interface a live driver implements later; no implementation ships here.

    ``match`` receives opaque frame bytes and returns an Observation. It must
    return UNKNOWN (never a guess) when no template clears its threshold.
    """

    def match(self, frame: bytes, at_seconds: float, process_alive: bool) -> Observation:
        ...


@dataclass
class NavigationMachine:
    min_confirmations: int = 3
    confidence_threshold: float = 0.90
    timeouts_s: dict[ScreenState, float] = field(
        default_factory=lambda: dict(DEFAULT_TIMEOUTS_S)
    )
    state: ScreenState = ScreenState.UNKNOWN
    entered_at: float = 0.0
    abort_reason: Optional[str] = None
    history: list[tuple[ScreenState, float]] = field(default_factory=list)
    _candidate: Optional[ScreenState] = None
    _streak: int = 0
    _action_issued_for: Optional[ScreenState] = None

    def __post_init__(self) -> None:
        if self.min_confirmations < 1:
            raise ValueError("min_confirmations must be >= 1")
        if not 0.0 < self.confidence_threshold <= 1.0:
            raise ValueError("confidence_threshold must be in (0, 1]")
        self.history.append((self.state, self.entered_at))

    # -- queries ---------------------------------------------------------
    @property
    def aborted(self) -> bool:
        return self.state is ScreenState.ABORTED

    @property
    def timing_allowed(self) -> bool:
        """Benchmark timing may start only in confirmed gameplay."""
        return self.state is ScreenState.GAMEPLAY

    def permitted_action(self) -> Optional[str]:
        """The one action the driver may take now, or None to wait.

        A navigation action is issued at most once per state entry, so a
        driver polling in a loop cannot spam Start/confirm presses.
        """
        if self.aborted:
            return None
        action = NAVIGATION_ACTION[self.state]
        if action is None:
            return None
        if self.state is ScreenState.GAMEPLAY:
            return action  # skating inputs are continuous once confirmed
        if self._action_issued_for is self.state:
            return None
        return action

    def mark_action_issued(self) -> None:
        if self.permitted_action() is not None and self.state is not ScreenState.GAMEPLAY:
            self._action_issued_for = self.state

    # -- feeding observations -------------------------------------------
    def observe(self, obs: Observation) -> ScreenState:
        if self.aborted:
            return self.state
        if not obs.process_alive:
            return self._abort("process_died", obs.at_seconds)
        if obs.at_seconds - self.entered_at > self.timeouts_s[self.state]:
            return self._abort(f"timeout_in_{self.state.value}", obs.at_seconds)

        effective = self._effective_state(obs)
        if effective is None or effective is self.state:
            # Unknown, low confidence, wrong highlight, or a re-confirmation
            # of the current state: no advance, streak reset.
            self._candidate, self._streak = None, 0
            return self.state
        if effective not in ALLOWED_TRANSITIONS[self.state]:
            return self._abort(
                f"unexpected_state_{effective.value}_from_{self.state.value}",
                obs.at_seconds,
            )
        if effective is self._candidate:
            self._streak += 1
        else:
            self._candidate, self._streak = effective, 1
        if self._streak >= self.min_confirmations:
            self.state = effective
            self.entered_at = obs.at_seconds
            self._candidate, self._streak = None, 0
            self._action_issued_for = None
            self.history.append((self.state, obs.at_seconds))
        return self.state

    def _effective_state(self, obs: Observation) -> Optional[ScreenState]:
        if obs.state is ScreenState.UNKNOWN or obs.confidence < self.confidence_threshold:
            return None
        if obs.state is ScreenState.MAIN_MENU and obs.highlighted_item != "continue_career":
            return None  # menu visible but selection unknown/wrong: never confirm
        return obs.state

    def _abort(self, reason: str, at_seconds: float) -> ScreenState:
        self.state = ScreenState.ABORTED
        self.abort_reason = reason
        self.entered_at = at_seconds
        self.history.append((self.state, at_seconds))
        return self.state


# -- template manifest ----------------------------------------------------
_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_TEMPLATE_STATES = {s.value for s in ScreenState} - {"unknown", "aborted"}


def validate_template_manifest(manifest: dict) -> list[str]:
    """Validate a template manifest; returns a list of problems (empty = ok).

    No real templates ship in this change: capturing them needs a live game
    run, which is stopped. A manifest entry must pin the source screenshot
    by SHA-256 and the capture resolution so templates cannot silently drift
    across builds, resolutions, or HUD settings.
    """
    problems: list[str] = []
    if manifest.get("schema") != 1:
        problems.append("schema must be 1")
    templates = manifest.get("templates")
    if not isinstance(templates, list) or not templates:
        return problems + ["templates must be a non-empty list"]
    seen_states: set[str] = set()
    for i, t in enumerate(templates):
        where = f"templates[{i}]"
        if not isinstance(t, dict):
            problems.append(f"{where}: not an object")
            continue
        state = t.get("state")
        if state not in _TEMPLATE_STATES:
            problems.append(f"{where}: state must be one of {sorted(_TEMPLATE_STATES)}")
        elif state in seen_states:
            problems.append(f"{where}: duplicate template for state {state}")
        else:
            seen_states.add(state)
        if not _SHA256_RE.match(str(t.get("source_screenshot_sha256", ""))):
            problems.append(f"{where}: source_screenshot_sha256 must be 64 hex chars")
        roi = t.get("roi")
        if (
            not isinstance(roi, list)
            or len(roi) != 4
            or any(not isinstance(v, (int, float)) or not 0.0 <= v <= 1.0 for v in roi)
            or roi[0] >= roi[2]
            or roi[1] >= roi[3]
        ):
            problems.append(f"{where}: roi must be [x0,y0,x1,y1] normalized, x0<x1, y0<y1")
        threshold = t.get("threshold")
        if not isinstance(threshold, (int, float)) or not 0.5 < threshold <= 1.0:
            problems.append(f"{where}: threshold must be in (0.5, 1]")
        resolution = t.get("capture_resolution")
        if (
            not isinstance(resolution, list)
            or len(resolution) != 2
            or any(not isinstance(v, int) or v <= 0 for v in resolution)
        ):
            problems.append(f"{where}: capture_resolution must be [width, height] positive ints")
        if state == "main_menu" and t.get("highlighted_item") != "continue_career":
            problems.append(f"{where}: main_menu template must pin highlighted_item=continue_career")
    missing = _TEMPLATE_STATES - seen_states
    if missing:
        problems.append(f"missing templates for states: {sorted(missing)}")
    return problems


def manifest_digest(manifest: dict) -> str:
    """Stable digest to record in run evidence alongside results."""
    canonical = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(canonical).hexdigest()


def replay(observations: Iterable[Observation], **kwargs) -> NavigationMachine:
    """Feed a recorded observation stream through a fresh machine (offline)."""
    machine = NavigationMachine(**kwargs)
    for obs in observations:
        machine.observe(obs)
    return machine
