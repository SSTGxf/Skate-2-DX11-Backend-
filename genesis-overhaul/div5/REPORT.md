# Division V Report — Skate Ecosystem (Genesis 2027)

Date: 2026-12-31. Location: `~/workspace/genesis-overhaul/div5/`
(3,028 lines incl. tests/demo/docs; source aggregate sha256
`4925d29f3630e8137b7647c37436fd002c28c54987901bab4b9dc99043af3b9a`).

## Boundaries honored

No GitHub writes. No Skate launch or physical test (Seth's stop stands).
No PC access. No Discord client, no sockets, no network. VM-only,
offline, dependency-free C++17.

## Classification

- **60 guest FPS = TARGET**, not a result. Encoded in
  `pacing::classify_fps()` (`is_result() == false` for targets).
- **46.244 pilot FPS = HISTORICAL**, supplied, not reproduced.
- **All numbers below = SYNTHETIC** (injected clocks, analytic
  trajectories, seeded loss/reorder/tamper).
- **Physical performance = NOT MEASURED.**

## Implemented

1. **Skate EDRAM** (`edram`): 10 MiB residency budget with
   all-or-nothing admission, priority eviction (pinned exempt, failed
   plans leave state untouched; 1280x720 4xMSAA color correctly rejected
   as exceeding EDRAM), dirty-tile tracker (clipped rects, priority +
   first-dirtied order), per-frame resolve planner (byte budget, batch
   caps, oversize anti-deadlock, defer-never-drop, zero-budget defers all).
2. **Frame pacing limiter** (`pacing`): deadline slot reservation on an
   injected clock, missed-deadline counting, resync instead of catch-up
   bursts, EMA FPS/jitter from synthetic present timestamps.
3. **Screen-state benchmark validator** (`screen_state`): Press START →
   Main Menu → Continue Career highlighted (highlight text checked) →
   Loading → Gameplay confirmed by 3 consecutive automated observations
   before skating input/timing; death stops inputs immediately; blind
   timer and manual screenshot never validate; low-confidence/stale decay
   to Unknown; invalid transitions (e.g. Unknown→Gameplay) rejected;
   trace replay names violations including the stopped-campaign shape
   (timing in menu, skating keys in menu, input after death).
4. **Project Session protocol** (`crypto`, `session_protocol`):
   SHA-256/HMAC-SHA256 from scratch (FIPS/RFC 4231 vectors pass), fixed
   authenticated wire format (tag verified constant-time before fields are
   trusted, session binding, anti-replay window, skew gates), snapshot
   interpolation (lerp/nlerp, capped extrapolation then hold), and a
   deterministic synthetic-client simulation.
5. **Discord Rich Presence** (`discord_presence`): RPC payload parser
   (READY / SET_ACTIVITY / ERROR / join-spectate), IPC framing with
   unknown opcodes staying Unknown, reconnect tracker with exponential
   backoff + seeded jitter + attempt cap. Unknown cmd/evt/activity-type/
   missing-field/malformed input stays Unknown; presence is never
   benchmark evidence.

## Test evidence (actual runs, VM)

- Release build: clean, `-Wall -Wextra -Wpedantic`, no warnings.
- `./build/div5_tests`: **356 checks, 0 failures** (also under
  ASan+UBSan Debug build; `ctest` 1/1 passed).
- Synthetic session (3 clients, 20 Hz send, 60 Hz render, 100 ms interp
  delay, 5% seeded loss, 10% reorder): sent=300, delivered=287, lost=13,
  auth_rejected=0, samples=540 (502 interpolated, 38 extrapolated),
  mean interpolation error 0.0015 m, max 0.0111 m vs analytic truth.
  Tamper injection (every 10th tag corrupted) rejected all corrupted
  packets; 60% loss run still sampled without unbounded drift.
  Same-seed rerun bit-identical (deterministic).
- Demo (`div5_synthetic_demo`) prints the classification table above with
  every figure labelled TARGET / HISTORICAL / SYNTHETIC / NOT MEASURED.

Build directories were removed after verification; rebuild with the
commands in README.md.

## Not done / next gates (need Seth's go, not assumed)

- Any Skate launch, screen capture, or physical FPS measurement — blocked
  by Seth's standing stop.
- Wiring the validator to a real recognizer, the EDRAM model to a real
  renderer, Session packets to real sockets, or presence to a real
  Discord IPC pipe.
- GitHub publication of any of this.
