# Direct3D 11 backend

A second graphics backend for the ReXGlue Xenos GPU plugin, beside the Direct3D 12 one. It targets **feature level 11_0 and shader model 5.0**, the level of a GeForce GTX 400/500, on every GPU. It uses no Direct3D 12, D3D11On12, DXIL, rasterizer ordered views, conservative rasterization, wave operations, tiled resources or typed UAV loads.

**Status:** verified with synthetic GPU scenes on software adapters only. It has not run the game, and it has not run on a physical GPU. See [testing](D3D11_TESTING.md) and [known issues](D3D11_KNOWN_ISSUES.md).

## Selecting it

| Way | How |
| --- | --- |
| Launcher | **Launch Skate 2 - DX11.cmd**, **- DX11 Performance.cmd**, **- DX11 Diagnostics.cmd**; **- DX12.cmd** for the same settings with Direct3D 12 |
| Command line | `skate2.exe --gpu_backend=d3d11` |
| In the game | F4, `GPU` category, `gpu_backend`; needs a restart |

`gpu_backend` accepts `any` (default, Direct3D 12 on Windows), `d3d12`, `d3d11` and `vulkan`. A backend that can't start is an error. No other backend is started instead.

The launcher also checks that the installed runtime contains the Direct3D 11 backend, because an older runtime ignores the option and would start Direct3D 12.

## Settings

All are in the F4 menu, and can be given as `--name=value`.

| Setting | Default | Meaning |
| --- | --- | --- |
| `d3d11_feature_level` | `profile` (11_0 when profile off) | `11_0` requests only that level and uses no optional features, even on newer GPUs. `max` allows optional features where the device has them. The DX11 and DX11 Performance launchers use `max`; the Momentum profile chooses capability-checked settings |
| `d3d11_adapter` | `-1` | DXGI adapter index. `-1`: a physical one, high-performance first. `-2`: WARP |
| `d3d11_memory_budget_mb` | `0` | Video memory to assume. `1280` simulates a GTX 570. `0`: what the adapter reports |
| `d3d11_present_idleclean_sync` | `false` | Same wait as the port's `d3d12_present_idleclean_sync`. The launchers enable it for Direct3D 12 only. Direct3D 11 orders uploads and rendering itself, so here it only makes the CPU and the GPU take turns |
| `d3d11_stencil_transfer_scan` | `false` | Experimental. At `11_0`, find out which stencil bits are used before transferring them. Slower on the GTX 570 |
| `d3d11_present_sync_interval` | `0` | Host presentation interval. `0` never blocks the game's rendering |
| `d3d11_output_fps_limit` | `0` | Host gameplay presentation cap: 0 (unlimited), 30, 40, 60, or any integer 1–240. Hot reload; UI drawing bypasses the cap. |
| `d3d11_max_frame_latency` | `0` | Frames DXGI may queue. `0`: its default |
| `d3d11_allow_variable_refresh_rate_and_tearing` | `true` | Tearing and VRR where supported |
| `d3d11_shader_storage` | `true` | Persistent shader cache |
| `readback_memexport_fast` | `true` | Shared with Direct3D 12. `false`: exact readback |
| `d3d11_debug` | `false` | Direct3D debug layer |
| `gpu_telemetry_csv`, `gpu_telemetry_json` | empty | Statistics output, for either backend. See [benchmarking](BENCHMARKING.md) |

Internal resolution (`draw_resolution_scale_x/y`), VSync, fullscreen and the original/60/higher/unlimited guest frame rate modes are the existing settings and work the same way. The simulation and the frame rate hook weren't changed.

## How the source is organized

The SDK is pinned to ReXGlue v0.10.0 and patched when building:

- `sdk-overlay/` has the new files, at their paths in the SDK.
- `patches/rexglue-0.10.0-d3d11-backend.patch` has the changes to existing files.
- `scripts/Apply-Skate2SdkPatches.ps1` applies both after the port's other patches. It can be run again.
- `scripts/dev/update_sdk_overlay.py` regenerates both from an SDK checkout.

Nothing in the backend is specific to Skate 2. What is specific stays in the launcher and in `skate2/src`.

| Part (`src/graphics/d3d11`, unless noted) | Role |
| --- | --- |
| `src/ui/d3d11/d3d11_provider` | Adapter selection, device, feature level policy, debug layer |
| `src/ui/d3d11/d3d11_presenter`, `d3d11_immediate_drawer` | Swap chain, guest output painting, UI |
| `graphics_system` | Entry point for the plugin |
| `command_processor` | Draws, state caching, frames, swaps, queries, device loss |
| `command_processor_memory` | Memory export and readback |
| `pipeline_cache`, `shader_storage` | Shaders, state objects, persistent cache |
| `dxbc_shader_model_5_0`, `dxbc_util` | 5.1 to 5.0 conversion of built-in shaders, checksums |
| `render_target_cache`, `render_target_cache_shaders` | EDRAM |
| `shared_memory`, `scaled_resolve_memory` | Guest memory and its scaled copies |
| `texture_cache`, `primitive_processor` | Textures, index conversion |
| `src/graphics/gpu_telemetry` | Statistics, used by both backends |

## Shaders

Guest shaders are translated straight to shader model 5.0 DXBC by the SDK's existing translator, with a new option. The default 5.1 output for Direct3D 12 is unchanged. In 5.0 mode it emits 5.0 register declarations, and it applies texture swizzles in the shader, because feature level 11_0 views can't. Built-in compute shaders are converted from their 5.1 bytecode when first used, or are compiled for 5.0.

The runtime validates all bytecode at creation. A shader that fails is logged and counted (`failed_draws`), never replaced silently.

The persistent cache is `cache/shaders/d3d11/<title>-<configuration>.rxd11`. It stores guest microcode and the variants used, not host bytecode, so it stays valid across GPUs and drivers. It's keyed by the translator version and by the capabilities that affect the variants. Every record has a checksum. A damaged file is cut at the first bad record and refilled, and another version clears it. Each configuration, such as a resolution scale, has its own file. Shaders are created at startup on worker threads.

Draws always wait for their shaders. There is no mode that skips draws while compiling.

## EDRAM

The Xbox 360 GPU renders to 10 MB of embedded memory that games address freely. Each range has an owner among host render targets. When a draw uses a range owned by another target, the contents are transferred by drawing with a shader that reinterprets the bits: between formats, color and depth, MSAA modes and pitches, including surfaces that wrap around the end. By default, that's done as soon as the owner changes. The [optimizations](D3D11_OPTIMIZATIONS.md) delay it until the contents are needed, and avoid it if they aren't. Without 8 stencil bits in one pass (`SV_StencilRef` is optional, and absent on Fermi), stencil is transferred one bit at a time, in eight passes.

Resolves run on the GPU: the source is dumped to an EDRAM buffer by compute, then copied to guest memory in its tiled layout. Nothing is read back to the CPU unless readback is enabled.

This matches the Direct3D 12 backend's `rtv` path. The port's launchers use Direct3D 12's `rov` path, which feature level 11_0 can't have. The two differ in blending precision and MSAA details, so small differences from the Direct3D 12 launcher are expected.

## Memory export and readback

- **Vertex shaders** can't write to buffers on 11_0. They're converted to compute shaders and dispatched once per index after the draw.
- **Pixel shaders** write to a UAV that is then copied range by range.
- **Fast readback** (default) uses the previous result and doesn't wait, as with Direct3D 12.
- **Exact readback** is batched. All pending ranges are read together, before the first event that lets the CPU see that the GPU is done.

Every wait, byte and draw of this is counted in the statistics. What Skate 2 itself exports has not been measured.

## Memory

Textures not used recently are evicted when the total passes the budget. What the current frame needs is never evicted, so a budget can be exceeded; statistics show the budget and the use. Guest memory is mirrored in one 512 MB buffer, which matters for the GTX 570: see [known issues](D3D11_KNOWN_ISSUES.md).

## Presentation

A flip-model swap chain is used where Windows supports it, with tearing when allowed, and a blit-model one otherwise. The guest and the display are independent: the newest guest frame is shown at each presentation. Statistics count presents submitted, presents displayed, presents that repeated a guest frame, and guest frames never shown, so duplicated frames can be told from slow rendering.

Overlays such as RivaTuner Statistics Server draw from inside `Present`, on the game's own Direct3D 11 context. So presenting is done under the context lock, and with the original default state of the context, while everything else uses a separate one. It's that way around because in states made by an application, the Direct3D 10 methods silently do nothing, and an overlay may use them. If an overlay is loaded, the presenter counts what's drawn during `Present`, and the log says whether the overlay draws. If it doesn't, presenting without `DXGI_PRESENT_DO_NOT_WAIT` is tried. `--d3d11_present_separate_state=false` (`-OverlayCompatibility`) shares the state instead, which can corrupt the picture. It never waits for the display there, because that would stop the game's rendering: a frame latency waitable object is awaited before, without a lock. `present_locked_us` in the statistics is the time the lock was held.

### Native output limiter (SplitFrame)

In F4, set **UI/D3D11 → d3d11_output_fps_limit** to 30, 40, 60 or a custom integer (1–240). Set it back to 0 for the previous unlimited behavior. Close F4 for capped gameplay.

From an installed player folder:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Launch-Skate2.ps1 -Backend d3d11 -FrameRate unlimited -RenderScale 2 -OutputFps 30
```

The existing Skate 2 frame-rate hook changes a guest presentation interval register and guest refresh. This new setting instead limits **host DXGI paints** before any backbuffer work, using monotonic high-resolution deadlines, phase correction, missed-slot skipping and no sleeps on the guest GPU or UI thread. Guest command processing, mailbox refresh, vblank, simulation clocks and audio settings are unchanged; the cap does not reduce the number of guest-rendered frames. DX12 is unchanged. Leaving the setting at 0 preserves the original path.

The cap is best effort: it admits frames only when new paint requests arrive, not at independent timer ticks. Source FPS below the target, irregular source cadence, UI overlays, DXGI blocking, compositor refresh and capture duplicates may prevent an exact lock. UI paints bypass the limiter to keep menus responsive. Use 30 for the 60 Hz / 2× SplitFrame test and keep the overlay closed. This is not a game simulation limiter or a guarantee of 30 distinct captured FPS.

Validation: deterministic portable pacing tests cover the timing math. Windows build/WARP checks and hardware tests are separate. On physical hardware, compare 0 and 30 in the same Skate 2 scene for 60 seconds, capture accepted and ETW-displayed presents, distinct source FPS, pacing, audio, replay, input and simulation speed. Then repeat with SplitFrame 2×. Do not treat accepted presents as displayed frames.

## Credits

The backend is derived from the Direct3D 11 backend of [ShiftGlue](https://github.com/arcanite24/shiftglue-sdk) by Brandon G. Neri (BSD), which is based on the ReXGlue and Xenia Direct3D 12 backend. From it come the device, presenter and UI drawer, and the base of the command processor, shader handling, textures, guest memory and index processing.

Added here:

- the EDRAM render target cache (ShiftGlue's was specific to another game), based on Direct3D 12's
- memory export from vertex and pixel shaders, and batched exact readback
- resolution scaling on 11_0 without tiled resources
- persistent shader storage, memory budgets, statistics and occlusion query scaling
- the backend selection and feature level policy, and the tests

No code was taken from GPL projects. The Shift and Catalyst ports were only read for reference.

See [Momentum hardware profiles](D3D11_MOMENTUM.md) for opt-in GF110 and RDNA2 tuning.
