# Direct3D 11: known issues and limits

For the port in general, see [known issues](KNOWN_ISSUES.md).

## Not verified yet

| What | State |
| --- | --- |
| Most of the game | Only a few minutes at a time were played on the RX 5700 XT and the GTX 570. No 60-minute session yet |
| The [optimizations](D3D11_OPTIMIZATIONS.md) of v0.2.0 | One minute each on the GTX 570 and the RX 5700 XT. Off unless turned on |
| The optimizations of v0.3.0 and [FSR](FSR.md) | Never run on a physical GPU or in the game. Off unless turned on |
| Simultaneous VSync, VRR, overlays | Only a window, fullscreen changes and the UI were checked, on software |
| GPU reset or driver crash | Detected and reported, but never provoked in a test |
| Adaptive tessellation | Implemented, but only the discrete and continuous modes have tests |

## Found in the game

The runs themselves are in the [README](../README.md#direct3d-11-test-results).

| Problem | State |
| --- | --- |
| Corrupted picture with an overlay running: beams, missing objects | Fixed, and confirmed in the game with MSI Afterburner |
| Pauses of 0.4 to 0.5 s in gameplay on the GTX 570 | Likely shader compilation in the driver and uploads. v0.3.0 has `prewarm` and `readahead` for them, not tried in the game |
| 2 to 3 FPS | Fixed: the presentation blocked the rendering |
| 30 FPS in gameplay on the RX 5700 XT | Improved to about 50 at 2x, with dips to 46 in a busy area. The limit is the CPU time of about 5,000 draws per frame. Being worked on |
| Pauses when loading or entering a new area | Fewer, not gone. The shader cache was cleared on every change of resolution scale, which is fixed |
| The overlay of RivaTuner Statistics Server (MSI Afterburner) doesn't show | Reported after the fix above. It now gets the state most games have when presenting. **Not confirmed yet.** If it still doesn't show, the log says whether it was loaded at all, and `-OverlayCompatibility` can be tried |
| 16 FPS on the GTX 570 | 44 FPS with the [optimizations](D3D11_OPTIMIZATIONS.md) in a one-minute run. Without them, moving data between render targets that share EDRAM takes about two thirds of the GPU time (45 of 67 ms on average). A first attempt to skip unneeded stencil passes made the same menu slower (79 ms per frame instead of 65), so it's off by default |
| The GTX 570 hangs (`0x887A0006`) | Three runs in a row hung within 3 to 20 seconds, with driver 388.13 on a card reported as overclocked. The next one, with driver 391.35 and the same build, ran for 130 seconds without a problem. So it's likely the overclock or the older driver, not the backend. An earlier build ran for 150 seconds with 388.13 |

## Unsupported

| What | What happens |
| --- | --- |
| Internal resolution below 1×, or between 1× and 2× | Not available. [Why](FSR.md#no-fractional-internal-resolution) |
| Memory export from tessellated (domain) shaders | Not exported. Logged |
| Pixel shader export where the destination isn't known, or spans over 128 MB | Not exported. Logged, and counted as `memexport_unresolved_draws` |
| Order between vertex and pixel export in the same draw | Vertex exports are done after the draw |
| Vertex shaders with export and vertex reuse | The compute version runs per index, so shared vertices export more than once, with the same result |
| Strips without primitive restart that use the index 65535 (or 4294967295) as a vertex | The strip restarts there. Direct3D 11 can't turn restarting off |
| Line patches | Not supported, as with Direct3D 12 |

If a scene uses one of these, it shows in the log. Whether Skate 2 does isn't known yet: that's one of the things [testing](D3D11_TESTING.md) finds out.

## Differences from Direct3D 12

- The port runs Direct3D 12 with `rov`, which blends and stores colors exactly as the console. Direct3D 11 has only the host render target path, as with Direct3D 12's `rtv`. Expect small differences in blending precision, and compare with `--render_target_path_d3d12=rtv` before reporting one as a Direct3D 11 bug.
- Direct3D 12 takes 4 of every 40 columns from the wrong row when resolving 4× multisampled depth. Direct3D 11 doesn't.
- Direct3D 12's setting to compile shaders asynchronously skips draws meanwhile. Direct3D 11 never does, so a new shader can cause a pause instead.

## GeForce GTX 570

Fermi has feature level 11_0 and shader model 5.0, and the backend uses nothing more by default. These are the open risks:

1. **512 MB buffer.** Guest memory is mirrored in one 512 MB buffer. Direct3D 11 only guarantees the larger of 128 MB and a quarter of video memory, which is 320 MB for this card. The driver does allow it on the tested GTX 570 (Windows 11, drivers 388.13 and 391.35). Others may not, and then the backend reports an error at startup.
2. **Memory.** That buffer is 40% of the 1280 MB. 1× scale is the realistic target. `d3d11_memory_budget_mb` is for trying it on another GPU, but it only limits textures: it doesn't make allocations fail as a full card would.
3. **Drivers.** The last ones for this card are from 2018, and it isn't supported by Windows 11 drivers.
4. **Speed.** Stencil transfers take eight passes, and vertex shader export runs as compute.

## Measuring

- Byte counts in the statistics are what was asked from Direct3D, not PCI Express traffic.
- `gpu_ms` is the time between timestamps around a frame, not the busy time of the GPU.
- Guest frames per second and displayed frames per second are different things.
