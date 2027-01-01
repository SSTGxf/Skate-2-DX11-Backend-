# Division V — Skate Ecosystem (Genesis 2027)

Offline C++17 library + synthetic tests. **No GitHub writes, no Skate
launch, no physical test, no PC, no Discord client, no sockets.** Seth's
stop on Skate launch/physical tests stands; this division is models,
validators, and protocol code exercised only by synthetic inputs on the VM.

## Classification (read first)

| Figure | Value | Classification |
|---|---|---|
| Guest FPS goal | 60 | **TARGET** — not a result, never reported as one |
| Pilot FPS | 46.244 | **HISTORICAL** — supplied from history, not reproduced here |
| Everything this code outputs | — | **SYNTHETIC** — injected clocks, analytic trajectories, seeded loss |
| Physical guest FPS | — | **NOT MEASURED** |

`div5::pacing::classify_fps()` encodes this in code: a target's
`is_result()` is false, and `measured` stays empty unless a run actually
produced a number (and then it is labelled SYNTHETIC).

## Modules

- `edram` — Skate/Xbox 360 EDRAM model: `ResidencyBudget` (10 MiB default,
  all-or-nothing admission, priority eviction, pinned surfaces, failed
  eviction plans leave state untouched), `DirtyTileTracker` (clipped
  rect marking, priority + first-dirtied order), `plan_resolves`
  (per-frame byte budget, batch caps, oversize-tile anti-deadlock,
  over-budget tiles deferred never dropped, zero budget defers all).
- `pacing` — `FramePacer` deadline limiter on an injected monotonic clock:
  slot reservation + wait computation, missed-deadline counting, resync
  instead of catch-up bursts, EMA measured FPS/jitter from present
  timestamps. Plus the evidence classification above.
- `screen_state` — Screen-aware benchmark validator encoding the stopped
  Momentum campaign rule: Press START → Main Menu → Continue Career
  highlighted → Loading → confirmed Gameplay (3 consecutive automated
  observations) before skating input or benchmark timing; game death stops
  inputs immediately; blind-timer and manual-screenshot claims never gate
  anything; low confidence / stale observations decay to Unknown;
  `validate_trace()` replays observation+input traces and names violations
  (`skating_before_gameplay@…`, `input_after_death@…`,
  `manual_screenshot_as_proof@…`).
- `crypto` — Dependency-free SHA-256/HMAC-SHA256 (FIPS 180-4 and RFC 4231
  vectors in tests), constant-time tag compare.
- `session_protocol` — Project Session authenticated packets (fixed wire
  format, HMAC tag verified before fields are trusted, session binding,
  64-deep anti-replay window, clock-skew gates), snapshot interpolation
  (out-of-order insert, duplicate drop, lerp/nlerp, capped extrapolation
  then hold), and `run_synthetic_session()`: deterministic seeded synthetic
  clients (loss/reorder/tamper injection) with interpolation error vs
  analytic ground truth.
- `discord_presence` — Discord Rich Presence/RPC parser (READY,
  SET_ACTIVITY, ERROR, activity join/spectate), IPC framing, and a
  reconnect tracker (exponential backoff, seeded jitter, attempt cap,
  clean-close vs disconnect). **Unknown stays unknown:** unrecognized
  cmd/evt, unknown activity types, missing fields, and malformed JSON parse
  to Unknown/absent, never guessed; presence is never benchmark evidence
  (`benchmark_evidence_from_presence()` is always false).

## Build and test (VM, offline)

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
./build/div5_tests
./build/div5_synthetic_demo
ctest --test-dir build --output-on-failure
```

No dependencies beyond a C++17 compiler and CMake.
