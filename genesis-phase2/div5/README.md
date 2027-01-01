# Division V — Skate / Session / Discord (Genesis Phase II)

Local PC: `D:\SSTGxf\genesis-phase2\div5`. Phase I
(`D:\SSTGxf\genesis-overhaul\div5`, mirrored in `PHASE1-README.md` /
`PHASE1-REPORT.md`) is preserved unchanged; its sources are copied
byte-identical and still tested. **No game launch, no physical
benchmark, no sockets, no Discord client.** Pushed to
`genesis-2027` under `genesis-phase2/div5/` with Seth's authorization;
PC MSVC Release ctest 2/2 (356 + 90 synthetic checks).

## Classification

| Figure | Value | Classification |
|---|---|---|
| Guest FPS targets | 60 / 30 / 20 only | **TARGET** — never a result; any other target is rejected |
| Pilot FPS | 46.244 | **HISTORICAL** — supplied, not reproduced |
| Everything these tools output | — | **SYNTHETIC** — injected clocks and scenarios |
| Physical guest FPS | — | **NOT MEASURED** |

## Phase II integration

- `targets` — 60/30/20 only. Parsing, backend config, and overlay JSON
  all reject any other target; nothing is clamped or guessed.
- `backend` + `div5_backend` tool — Phase I EDRAM residency/dirty-tile
  resolve planning, frame pacing, and screen-state validation behind
  one per-frame engine step. Skating input and benchmark timing are
  gated on confirmed gameplay (Press START → Main Menu → Continue
  Career highlighted → Loading → 3× Gameplay); game death stops inputs
  immediately; attempted inputs in the wrong state are named
  violations. Emits one overlay-state JSON object per frame.
  Scenarios: `clean`, `menu-violation`, `death`.
- `overlay` + `div5_overlay` tool — renders backend JSON as a text
  overlay (target labelled TARGET, synthetic measured or NOT
  MEASURED, screen gate, EDRAM, deferred tiles, violations) with an
  optional synthetic Discord IPC feed. Unknown/malformed JSON stays
  Unknown/invalid.
- `session_lifecycle` + `div5_session` tool — synthetic host/client
  lifecycle over the Phase I authenticated protocol: Hello → Auth →
  Active (State/Input/Ping/Pong) → Bye → Closed, plus Expired on
  stalled handshake. State-before-Auth, replay, and tampered packets
  are rejected and counted. In-process loopback only.
- `discord_ipc` — IPC byte-stream framing into the presence tracker.
  Unknown opcode, unrecognized cmd/evt, and malformed JSON stay
  Unknown end to end, including in the overlay; presence is never
  benchmark evidence. Partial frames are buffered, not guessed.
- Backend/overlay seam: `backend::IFrameSource` / `IOverlaySink` is
  the interface a live backend/overlay pair would implement. Wiring
  it into the actual Skate 2 DX11 backend tree is **not done** in this
  phase (see report: blocked/partial) and needs Seth's go; no game
  launch or physical benchmark either way.

## Build and test (synthetic, serialized)

```bat
cmake -S . -B build-pc -G "Visual Studio 17 2022" -A x64
cmake --build build-pc --config Release
build-pc\Release\div5_tests.exe
build-pc\Release\div5_phase2_tests.exe
build-pc\Release\div5_backend.exe --target 60 --scenario clean | build-pc\Release\div5_overlay.exe --discord unknown
build-pc\Release\div5_session.exe
ctest --test-dir build-pc -C Release --output-on-failure
```
