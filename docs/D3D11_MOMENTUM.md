# Momentum — GF110 and RDNA2 hardware policies

This is an experimental runtime, based on v0.3.0 Fidelity. It is not a claim
that either GPU is faster yet. Momentum is on main; the newer [Overdrive](D3D11_OVERDRIVE.md) preset is opt-in. Prefer the paired DLLs
from a passing Windows CI package; do not mix runtime versions.

## Hardware policies

`--d3d11_hardware_profile=off` is the default. `auto` detects only listed
discrete GF110 and RDNA2 PCI device IDs, after DXGI has selected the adapter.
Unknown GPUs (including RDNA1, newer architectures and unlisted RDNA2 APUs)
and WARP stay on the previous path. `gf110` and `rdna2` explicitly force a
policy for controlled comparisons; they do not change the selected adapter
or manufacture unsupported features.

| Policy | Feature policy | Uploads | Memory | Transfer and fence work |
|---|---|---|---|---|
| Off / unknown | FL11_0 by default | Existing behavior | Existing behavior | Existing behavior |
| GF110 | FL11_0, portable shader model 5.0 | 64 KiB read-ahead blocks after 1 MiB per frame | DXGI budget where available, pressure-triggered idle target eviction | Existing v0.3 transfer/resolve optimizations plus local state cache and one-shot query flush |
| RDNA2 | FL11_1 where available; optional stencil reference output if supported | 256 KiB read-ahead blocks from first upload | DXGI budget where available | Existing v0.3 transfer/resolve optimizations plus local state cache and one-shot query flush |

`--d3d11_feature_level=profile` follows the hardware policy (off = original
FL11_0). Explicit `11_0` and `max` override it. If a legacy D3D11 runtime
rejects the FL11_1 request with E_INVALIDARG, retry the same adapter at 11_0.
The actual stencil-reference and constant-buffer capabilities are queried;
non-supported paths remain available. GF110 never needs a modern driver or
modified VBIOS. The stencil UAV scan remains off by default.

`--d3d11_optimizations=profile` selects the profile's preset. `none`, `all`
(the historical v0.3.0 set), and `v0.2` remain usable for A/B testing.
Override specific switches with e.g. `profile,-transfercache,-queryflush`.
The new switches are deliberately not enabled by the historical `all` preset.

| New switch | Implementation |
|---|---|
| transfercache | Within a single destination transfer batch, avoid identical PS shader/SRV binds and identical address constant maps. Reset every batch, opt out for the experimental stencil scan. No reordering or dropping draws. |
| queryflush | For frame/idle event waits, try a non-flushing query, submit once if needed, then poll with DONOTFLUSH. No guest fence is bypassed; existing device-loss and shutdown checks remain. |
| budgetaware | Clamp the dedicated-memory budget to a nonzero reported DXGI local budget where supported. Explicit budget overrides are preserved. Software and small integrated GPUs retain the original policy. |
| trimtargets | When estimated resource use or DXGI local pressure crosses 90%, check unused targets every 16 frames and remove eligible targets idle for 120 frames rather than 1,200. Existing ownership/reference checks stay in place; outside pressure the old cadence is used. |

The profiles also select read-ahead size and threshold if `readahead` is
enabled. The 512 MiB guest mirror remains unchanged; it cannot simply be
shrunk without a different memory/shader architecture. VRAM figures are
estimates, not hard allocation limits. FSR 1.0 remains an optional
presentation upscaler, not fractional guest-resolution rendering.

## Launch and compare

Install the package to an existing legitimate Skate 2 PC v0.1.1 installation.
Use:
- **Launch Skate 2 - GTX 570 Momentum.cmd** (1x, named GTX 570)
- **Launch Skate 2 - RDNA2 Momentum.cmd** (2x, explicitly forces RDNA2 policy;
  choose the correct adapter in a multi-GPU system or pass -AdapterName)
- **Launch Skate 2 - DX11 Momentum Auto.cmd** (1x, auto profile)

The original DX11/DX12 and GTX 570 baseline/optimized wrappers remain available.

Examples (PowerShell, from the game folder):

```powershell
.\scripts\Launch-Skate2.ps1 -Backend d3d11 -AdapterName 'GTX 570' -HardwareProfile gf110 -Optimizations profile -FeatureLevel profile -RenderScale 1 -FrameRate unlimited -Telemetry
.\scripts\Launch-Skate2.ps1 -Backend d3d11 -HardwareProfile auto -Optimizations 'profile,-transfercache' -RenderScale 2 -Telemetry
.\scripts\Benchmark-Skate2.ps1 -Backend d3d11 -RenderScale 2 -HardwareProfile rdna2 -Optimizations profile -Scene 'Community Center, fixed route'
.\scripts\Benchmark-Skate2.ps1 -Backend d3d11 -RenderScale 2 -HardwareProfile off -FeatureLevel max -Optimizations all -Scene 'Community Center, fixed route'
.\scripts\Benchmark-Skate2.ps1 -Backend d3d12 -RenderScale 2 -Scene 'Community Center, fixed route'
```

Record the same route, scale, clocks, driver, warm/cold shader cache and game
settings for each run. Test at least three runs per configuration, followed by
60 minutes of gameplay, menus and cutscenes. Use PresentMon or ETW for actual
displayed frames; backend guest frame counters are not displayed FPS. Keep
FSR, detailed GPU profiling and transfer tracing disabled for the initial A/B.

Telemetry includes requested/effective profile, adapter PCI IDs, driver,
effective optimization names, actual feature level, stencil capability,
constant-ring availability, dynamic memory budget, skipped transfer maps/
binds, frame-queue waits and explicit fence flushes. Compare FPS, 1% lows,
P99 frame time, render-target transfers, resolves, GPU and CPU times, and
memory usage. Verify a matching screenshot and no failed draws before
accepting a performance gain.

## Acceptance gates (not measured results)

- GF110: preserve FL11_0 compatibility and the previous short 44.1 FPS
  optimized run's visual quality; improve 1% lows and stutters at 1x.
- RDNA2: at matching quality, aim to match DX12 average FPS and 1% lows with
  no rendering regressions; diagnose differences with the recorded counters.
- RDNA1: off/auto with unknown ID preserves the previous policy; compare
  same settings and target no more than 2% regression.
- WARP: forced profiles compared against baseline at 1x and 2x, debug layer,
  transfer-cache isolation and simulated low-memory benchmark.
- Windows build, ABI comparison and test package from CI. Software tests
  cannot establish physical GF110 or RDNA2 performance.

Deferred: fractional internal resolution, native SplitFrame interop, further
shader ISA / instruction-level tuning, guest output pacing and any changes
that require real GPU traces. This branch does not alter DX12 rendering or
guest simulation/audio timing.
