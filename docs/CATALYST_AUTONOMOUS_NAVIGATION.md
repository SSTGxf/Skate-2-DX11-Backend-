# Catalyst autonomous navigation (offline design, not validated)

Status: **offline logic only. The game is not launched by anything here,
live Skate 2 testing is stopped, and the autonomous route is not
validated.** No new performance result is claimed in this document or in
the code it describes. The last pilot figure on record, 46.244 guest FPS
with residency on the GTX 570, predates this work and was not reproduced
by it.

## Why this exists

Project Momentum V2.2 (2026-12-30) first pointed Catalyst at Skate 2 on
the GTX 570. The pilot passed, then the launched campaign failed
navigation twice: the game crashed with `0xC0000409` while Catalyst kept
sending blind timed inputs, and on another run skating keys scrolled the
main menu instead of selecting Continue Career. Seth stopped all Skate 2
and Catalyst tests immediately. Original DLLs were restored and verified;
evidence is preserved outside this repository.

The lesson, per GPT's closed-loop design: Catalyst gameplay benchmarking
must be fully autonomous and screen aware. It must recognize each screen
state and confirm it before acting, detect game death and stop inputs at
once, and never treat a manual gameplay screenshot as Catalyst validation.

## What is implemented (offline, `tools/catalyst_offline/`)

### `screen_state.py` — navigation state machine

States: `unknown -> press_start -> main_menu -> loading -> gameplay`,
plus a terminal `aborted`. Rules:

- A state is entered only after consecutive observations (default 3) at
  or above the confidence threshold (default 0.90). One frame, a
  low-confidence frame, or an unknown frame never advances the machine;
  unknown frames reset the confirmation streak.
- `main_menu` confirms only when the matcher also reports
  `highlighted_item == "continue_career"`. A menu with any other item
  highlighted is not confirmable, so skating keys can never be sent into
  a menu whose selection is unknown.
- Each confirmed state permits at most one navigation action
  (`press_start`, then `select_continue_career`), issued once per state
  entry. `loading` permits no input at all. Skating inputs and benchmark
  timing are permitted only in confirmed `gameplay`.
- Process death, an unexpected state (for example gameplay straight from
  Press START), or a per-state timeout moves the machine to `aborted`,
  which permits no input ever again.
- `TemplateMatcher` is an interface (protocol) for a future live driver:
  frame bytes in, `Observation` out, `unknown` instead of a guess. No
  matcher implementation, screen capture, or input sending ships here.
- `validate_template_manifest` checks a JSON template manifest: one
  template per state, source screenshot pinned by SHA-256, normalized
  ROI, threshold, capture resolution, and the Continue Career highlight
  pinned on the menu template. `manifest_digest` gives a stable digest
  to record in run evidence. **No real templates are included**:
  capturing them needs a live run, which is stopped, and fabricated
  templates would be worse than none.

### `telemetry_percentiles.py` — distribution analysis

Reads the ReXGlue frame-counter CSV (`frame_time_us`), optionally
windowed by seconds since the first recorded guest swap, and reports
mean, stdev, p50/p90/p95/p99/p99.9, slowest-1% and slowest-0.1% tail
means (averages of the tail, not percentiles, matching
[BENCHMARKING.md](BENCHMARKING.md)), and counts over 16.7/33.3/50/100 ms.
Incomplete final lines are discarded and flagged. `--compare` reports
deltas between two captures with no verdict: a difference smaller than
the spread between repeated runs of the same setting is not a result.
Guest swap intervals are not display presentation or pure GPU time.

### `gates.py` — correctness gates

`evaluate_run` classifies recorded run evidence as
`valid_for_comparison` or `invalid` with named failures. A run is
invalid if, among other things: evidence did not come from the
autonomous driver, the process died, navigation aborted, the window lost
focus, the state history is not exactly Press START, menu, loading,
gameplay, timing started before gameplay was confirmed, any input was
sent in `unknown`/`loading`/`aborted`, skating input occurred outside
gameplay, the timed window is under 60 s or 1800 frames, or config
(backend, adapter, optimizations, render scale, frame-rate mode,
template manifest digest) is missing. `evaluate_comparison` additionally
requires at least 3 runs sharing every config field except
`optimizations`.

## Tests

Synthetic, offline, no game:

```text
python -m unittest discover -s tools/catalyst_offline/tests -v
```

Coverage includes the happy path, no-input/no-timing before gameplay,
single-frame and low-confidence rejection, menu-highlight enforcement,
process-death abort, unexpected-state abort, timeout abort, manifest
validation, known-value percentile/tail math, CSV windowing and partial
tails, delta-only comparison, and gate rejection of both 2026-12-30
failure modes.

## Blockers before any live use

1. Seth's stop on Skate 2 tests stands; a live run needs his explicit go.
2. Real templates must be captured from the actual build, resolution,
   and HUD settings, then pinned in a manifest. None exist yet.
3. A live driver (capture, matcher, input, process watch) does not exist
   in this repository and is out of scope for this change.
4. Until a full autonomous run passes the gates end to end, the route
   stays classified **not validated**, and no FPS figure from it may be
   quoted.
