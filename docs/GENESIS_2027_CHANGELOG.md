# Genesis 2027 changelog (branch `genesis-2027`)

## Worker 05 — Skate 2 DX11, offline Catalyst tooling

Baseline: `main` at `7db83ef` (Momentum V2.1). This branch adds offline
tooling only. The game was not launched, no input was sent, and no new
performance result is claimed. Live Skate 2 testing remains stopped
(Seth, 2026-12-30) and the autonomous navigation route remains not
validated. The pilot residency figure on record (46.244 guest FPS)
predates this change and was not reproduced by it.

### Added

- `tools/catalyst_offline/screen_state.py`: screen-state navigation
  state machine (Press START, main menu with Continue Career
  highlighted, loading, confirmed gameplay) with consecutive-confirmation
  and confidence thresholds, one navigation action per state entry, no
  input during loading, skating input and timing only in confirmed
  gameplay, and terminal abort on process death, unexpected state, or
  timeout. Includes the `TemplateMatcher` interface and template
  manifest validation/digest. No real templates ship; capturing them
  needs a live run.
- `tools/catalyst_offline/telemetry_percentiles.py`: offline percentile
  and slowest-tail analysis of guest frame-time CSV captures, with
  windowing, partial-tail handling, and delta-only comparison that
  refuses to declare a winner from two runs.
- `tools/catalyst_offline/gates.py`: correctness gates classifying run
  evidence as `valid_for_comparison` or `invalid` with named failures,
  including both 2026-12-30 failure modes (blind inputs after process
  death, skating keys in the menu) and timing-before-gameplay.
- `tools/catalyst_offline/tests/test_catalyst_offline.py`: synthetic
  offline unit tests for all of the above.
- `docs/CATALYST_AUTONOMOUS_NAVIGATION.md`: design, rules, test command,
  and blockers before any live use.

### Not done

- No live driver, screen capture, template matcher implementation, or
  real templates.
- No game launch, benchmark run, or FPS claim of any kind.
- Nothing merged to `main`; this work lives on `genesis-2027` only.
