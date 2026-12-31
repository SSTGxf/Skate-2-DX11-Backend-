# Momentum V2 — Overdrive (experimental)

Overdrive is an opt-in DX11 performance pass for GF110 and discrete RDNA2.
It keeps Momentum's `profile` and Fidelity's `all` presets unchanged, as well
as DX12. The hardware profile still determines feature availability; GF110
uses feature level 11_0 and never requires a new NVIDIA driver.

## Virtual EDRAM residency

The pre-existing GPU buffer is 2,048 guest tiles × 5,120 bytes = 10 MiB
at 1x resolution (40 MiB at 2x). It is a default GPU buffer, not dedicated
hardware eDRAM or a guarantee of physical VRAM residency. The host render
targets and the lazy ownership tracker remain authoritative. Direct resolves
take priority and do not write the scratch buffer.

With `resident`, the existing buffer also acts as a persistent tile cache.
Each valid 32-bit tile is identified by the source render target and column
layout. Draws conservatively invalidate the scissored tiles; ownership
changes, eager/lazy copies, fills, resolves that clear, target destruction
and host-depth scratch writes also invalidate metadata. No guest-memory
write, ownership transfer or required resolve is delayed by this update.

On a fallback resolve, the GPU dumps only the bounding rectangle of missing
tiles in each original dispatch (or skips that dispatch if all are valid).
This cannot increase the original number of dump dispatches. Metadata is
committed after dispatch submission and reset on dump failure. Mixed
64-bit source dumps and spans larger than one EDRAM address space use full
dumps and invalidate the cache. This reuses existing GPU allocation without
adding a second 10 MiB buffer; CPU metadata is about 33 KiB.

## Independently selectable switches

| Switch | Effect |
| --- | --- |
| resident | Persistent 32-bit EDRAM dump cache; conservative fallback for mixed/64-bit sources |
| resolveconstants | Avoid identical maps of the private transfer/resolve constant buffers, including across batches; repeated resolves need no constant maps |
| adaptiveupload | During upload-heavy frames, expand GF110 read-ahead to 128 KiB after 1 MiB and 256 KiB after 8 MiB; RDNA2 to 512 KiB after 8 MiB. Still stops at valid or unreadable pages, avoids uploading a subsequent requested range twice |

Adaptive upload requires `readahead`. Larger speculative reads are a tradeoff,
especially over PCIe 2.0; disable this switch if bandwidth or frame times worsen.
No extra large upload ring or staging buffer is allocated, given the GTX 570's
limited memory. The existing D3D11 shared-memory protection and ordering
mechanisms remain active.

## Install and compare

Use a passing Windows CI package from main and install the paired DLLs into an
existing compatible installation:

- **Launch Skate 2 - GTX 570 Overdrive.cmd**: GF110 at 1x, native MSAA, unlimited.
- **Launch Skate 2 - RDNA2 Overdrive.cmd**: RDNA2 at 2x; select the intended adapter.
- **Launch Skate 2 - DX11 Overdrive Auto.cmd**: auto-detect supported GPU at 1x;
  unknown adapters retain the old path.

For an isolated A/B, use the existing named Momentum launcher, then Overdrive,
with identical driver, clocks, game route, rendering settings and warmed shaders.
The Optimization Search script can also compare each switch with image validation
before timing, without changing installed game settings:

```powershell
.\scripts\Search-Skate2Optimizations.ps1 -HardwareProfile gf110 -AdapterName 'GTX 570' -Scale 1
.\scripts\Search-Skate2Optimizations.ps1 -HardwareProfile rdna2 -Scale 2
.\scripts\Launch-Skate2.ps1 -Backend d3d11 -AdapterName 'GTX 570' -HardwareProfile gf110 -FeatureLevel profile -Optimizations 'overdrive,-adaptiveupload' -RenderScale 1 -Telemetry
```

Counters: `resident_edram_tiles_requested`, `resident_edram_tiles_reused`
(actual tile work avoided, not hit rate before bounding-box expansion),
`resolve_dump_dispatches`, `resolve_dumps_skipped`, `rt_constant_uploads_skipped`,
`upload_readahead_bytes`, `uploads`, `upload_bytes`, and `upload_cpu_ns`.

## Validation and performance targets

- The prior Momentum hardware session on GTX 570 averaged about 41 guest FPS;
  the previous optimized test was reported at 40–60 FPS. Neither route was a
  controlled head-to-head comparison.
- Target 50–60 guest FPS at 1x, improved 1% lows and fewer upload stutters.
  These are development goals, not predicted or measured results. The cache
  cannot reproduce the Xbox 360's physical eDRAM bandwidth.
- Local portable checks exercise wrapped addresses, tile write rectangles,
  source/layout changes, reset, random cache operations and profile boundaries.
- Windows CI builds both DLLs, compares forced GF110/RDNA2 Overdrive images
  against the baseline at 1x/2x, exercises a partial-clear/scissored-draw scene
  with direct resolves disabled, compares isolated residency against baseline
  including random ownership and wraparound scenes, and runs debug/ABI/package
  checks. A successful WARP run is not physical GPU validation.
- On physical GTX 570 and RDNA2, verify image quality, zero failed draws,
  memory pressure, repeated frames, and matching 1% lows/P99 over at least
  three equal routes, then an extended session. Use displayed-frame capture
  separately if measuring the display rather than guest frames.
