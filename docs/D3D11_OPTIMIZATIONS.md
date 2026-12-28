# Direct3D 11 optimizations (v0.2.0, Fermi)

**State: test build.** Everything here passes the synthetic tests with identical images. In the first run on a GTX 570, `all` took gameplay from 15.5 to 44.1 FPS. The picture looked right to the player, but the run was only 70 seconds long, so it's all off unless a launcher or a setting turns it on.

## Why

In the recorded runs, Skate 2 moves about 43,000 to 48,000 EDRAM tiles between render targets in every frame. The whole EDRAM has 2,048, so that's all of it more than 20 times. On the GTX 570 this takes about two thirds of the GPU time (44 of 65 ms). On the RX 5700 XT at 2×, it's 7.3 of 20.5 ms in gameplay.

Most of this can't be needed by the game. The likely reason is the way the game lays out the EDRAM: color from tile 0, and depth from tile 1024. A full-screen effect drawn without a height limit looks like it uses everything from tile 0 to the end. So the depth buffer is converted to color, with nothing being drawn there, and then back to depth for the next draw. Without `SV_StencilRef`, which Fermi doesn't have, each way back takes ten passes over the area: depth, a stencil clear, and eight stencil bits.

`-TransferTrace` records what really happens. It writes a lot to the log, so don't use it when measuring speed.

## Switches

`--d3d11_optimizations=` takes `none` (the default, and the behavior before v0.2.0), `all`, or names with commas. A minus excludes one: `all,-lazy`. An unknown name is an error, not ignored. From the scripts: `-Optimizations "all,-lazy"`.

| Name | What it does | Needs |
| --- | --- | --- |
| `extent` | Calculates the vertices of simple screen-space draws on the CPU, so they only take the tiles they draw to. Also turns on `execute_unclipped_draw_vs_on_cpu` of the common code | - |
| `lazy` | Remembers what would have to be copied, and copies it when something needs it | - |
| `overwrite` | Doesn't copy what a draw is proven to replace | - |
| `clear` | Doesn't copy what gets cleared, and with `lazy` and `known`, also delays the clear | `lazy` for more than the same clear |
| `stencil` | Copies depth and stencil independently | `lazy` for any effect |
| `known` | Tracks values that are known, down to single stencil bits, and fills or clears instead of copying. Only the stencil bits that aren't known need a pass | - |
| `batching` | Copies the rest at once if a target needs its contents piece by piece | `lazy` |
| `shaders` | No integer division in the transfer and resolve shaders. Fermi has no hardware for it | - |
| `resolve` | Doesn't convert the same unchanged tiles for a resolve again | - |
| `memory` | Frees render targets not used for 1,200 frames | - |

Not part of `all`:

| Setting | |
| --- | --- |
| `--d3d11_stencil_transfer_scan=true` | Experimental. Made the GTX 570 about 20% slower |
| `--d3d11_gpu_profiling=true` | Separate GPU times for color, depth and stencil transfers, fills and dumps, and which stencil passes had an effect. Costs GPU time itself, so not for comparing frame rates |
| `--d3d11_transfer_trace=N` | Logs every owner change, copy, fill, clear and resolve in N frames, one in every 300 |
| `--d3d11_adapter_name="GTX 570"` | Chooses the GPU by name. An error if there's none, never another GPU instead |

## Lazy EDRAM ownership

The common `RenderTargetCache` decides which render target **owns** each EDRAM tile. It's shared with Direct3D 12 and Vulkan, and its decisions are unchanged. `EdramTracker` (`edram_tracker.cpp`) is new, only for Direct3D 11, and knows where the **contents** are.

For each tile of each target, and separately for depth and stencil, it has one of:

- the texture has the contents
- they have to be copied from another target
- they have to be filled with a known value

When the owner changes, only this is updated. If the new owner is where the contents came from, nothing has to be done at all: they are still there. If the previous owner didn't have them either, the new one points to where they really are.

The copy is done right before:

- a draw that reads, blends with, tests against or only partially replaces them, in the tiles it can touch
- a resolve
- a partial clear
- anything else being written where they still have to be copied from

What nothing needs anymore is discarded when the owner changes. That also means the sources never form a cycle, and that a target can only be freed when nothing refers to it.

**When it can't be proven, it's copied.** For `overwrite`, a draw has to be a single axis-aligned rectangle with its vertices calculated on the CPU, from memory the GPU hasn't written to, without culling, user clip planes, vertex kill, perspective, or being outside of the depth range. Its state must have no blending, partial write mask, alpha test, alpha to coverage, pixel discard, or depth and stencil tests that can fail. Only tiles entirely inside, with all samples, count.

**Exception:** the depth of `D24FS8` buffers is always copied immediately, as the host has more precision than the guest there. Skate 2 uses `D24S8` in all recorded logs.

## Statistics

In the CSV and JSON of `-Telemetry`. Tiles are counted once for color or depth, and once for stencil.

| Column | |
| --- | --- |
| `edram_tiles_requested` | Would be copied without the tracking |
| `edram_tiles_copied`, `edram_stencil_tiles_copied`, `edram_tiles_filled` | Done |
| `edram_tiles_returned`, `_cleared`, `_overwritten`, `_dead` | Avoided: already there, cleared, replaced by a draw, or never needed |
| `edram_tiles_deferred`, `edram_transfer_batches` | Delayed, and how many times something was copied or filled |
| `edram_tiles_pending`, `edram_tiles_pending_peak` | Waiting to be copied |
| `rt_transfer_draws`, `rt_transfer_tiles`, `stencil_passes`, `stencil_passes_avoided` | Work given to the GPU |
| `resolve_dump_dispatches`, `resolve_dumps_skipped` | Resolves |
| `render_targets_created`, `render_targets_destroyed` | |
| `gpu_transfer_ms`, `gpu_resolve_ms`, `gpu_output_ms` | GPU time, from timestamps read without waiting |

What isn't in any of the parts of the GPU time is mostly the game's own rendering. The JSON has the commit of the build and the optimizations used.

## Validation

| Check | Result |
| --- | --- |
| Tracker against a model of the EDRAM: random owner changes, draws, clears and resolves, in all 64 combinations of its options | No difference |
| Same test with mistakes made in the tracker on purpose | All found |
| 78 GPU scenes, 24 of them random and 8 with wraparound, `all` against `none`, at 1× and 2×, with and without `SV_StencilRef` | Identical bytes |
| Each switch alone, and everything without it | Identical bytes |
| 96 more random scenes | Identical bytes |
| Against Direct3D 12 `rtv`, except for the wraparound scenes | Identical bytes |
| The game on a GTX 570, 70 seconds | No failed draws, and the picture looked right to the player. Not compared with `none` side by side |

All of it except for the game was on software: a Vulkan driver through Wine, and, except for the 96 more scenes, Windows Server 2022 with WARP in the [Actions](https://github.com/SSTGxf/Skate-2-DX11-Backend-/actions) of this repository, where the debug layer reports nothing either.

**CPU time.** The tracking takes about 1.2 ms per frame in the worst case that was made up for it, with the whole EDRAM changing the owner 30 times (measured on a server CPU). With `extent`, the owner changes much less.

In a frame made to use the EDRAM the way Skate 2 does, copied tiles went from 24,704 to 554, and stencil passes from 56 to 1. **This is a count of the work in a made-up frame, not a frame rate.**

## In the game

GTX 570, 1×, driver 391.35, build 3e2a516, frames with more than 3,500 draws. The routes weren't the same.

| | `none` | `all` |
| --- | --- | --- |
| Frame rate | 15.5 FPS | 44.1 FPS |
| 1% low | 5.5 FPS | 12.2 FPS |
| GPU time | 64 ms | 22.1 ms |
| EDRAM transfers | 39 ms | 1.3 ms |
| Resolves | 8 ms | 6.2 ms |
| Tiles transferred | 46,000 | 6,300 |
| Stencil passes | 266 | 100 |

The worst frames with `all` were 0.36 and 0.52 s long, with 17 and 15 pipelines created, and 36 and 47 MB uploaded. In gameplay, 5 of 1,236 frames took over 40 ms.

**Precision.** Avoiding a copy also avoids its rounding. On devices that store 24-bit depth inexactly, each copy may change it by the smallest step, so there the optimized result is the more exact one. The random scenes only use values that every device stores exactly, so that the comparison can be strict. `edram_depth_precision` measures it for the device.

**A bug found on the way.** Resolving the part of a render target that continues at the beginning of the EDRAM, from a surface that starts there, gave zeros. It's fixed in Direct3D 11. Direct3D 12 has the same bug, and is unchanged, as this update must not affect it.
