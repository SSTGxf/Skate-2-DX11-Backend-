# Direct3D 11: known issues and limits

For the port in general, see [known issues](KNOWN_ISSUES.md).

## Not verified yet

| What | State |
| --- | --- |
| The game | Never run with this backend. Rendering, performance and stability are unknown |
| RX 5700 XT, GTX 570, any physical GPU | Never run. All results are from software adapters |
| Simultaneous VSync, VRR, overlays | Only a window, fullscreen changes and the UI were checked, on software |
| GPU reset or driver crash | Detected and reported, but never provoked in a test |
| Adaptive tessellation | Implemented, but only the discrete and continuous modes have tests |

## Found in the first run of the game (RX 5700 XT, 27 December 2026)

| Problem | State |
| --- | --- |
| Corrupted picture with an overlay running: beams, missing objects | Fixed and covered by a test. Not confirmed in the game yet |
| 2 to 3 FPS | Fixed: the presentation blocked the rendering. The next version averaged 35 FPS over a session on the same PC |
| About 30 FPS in gameplay (1×, 60 FPS mode) | Being worked on. Gameplay has about 5,000 draws per frame, and the frames took more than 16.7 ms, which the 60 FPS mode rounds down to 30. Redundant state changes and a wait between the CPU and the GPU were removed after that. Not measured in the game yet |
| Pauses of up to 0.7 s when loading or entering a new area | Partly explained: the shader cache was cleared on every change of resolution scale, which is fixed. The rest isn't known yet |

## Unsupported

| What | What happens |
| --- | --- |
| Memory export from tessellated (domain) shaders | Not exported. Logged |
| Pixel shader export where the destination isn't known, or spans over 128 MB | Not exported. Logged, and counted as `memexport_unresolved_draws` |
| Order between vertex and pixel export in the same draw | Vertex exports are done after the draw |
| Vertex shaders with export and vertex reuse | The compute version runs per index, so shared vertices export more than once, with the same result |
| Strips without primitive restart that use the index 65535 (or 4294967295) as a vertex | The strip restarts there. Direct3D 11 can't turn restarting off |
| Line patches | Not supported, as with Direct3D 12 |

If a scene uses one of these, it shows in the log. Whether Skate 2 does isn't known yet: that's one of the things [testing](D3D11_TESTING.md) finds out.

## Differences from Direct3D 12

- The port runs Direct3D 12 with `rov`, which blends and stores colors exactly as the console. Direct3D 11 has only the host render target path, as with Direct3D 12's `rtv`. Expect small differences in blending precision, and compare with `--render_target_path_d3d12=rtv` before reporting one as a Direct3D 11 bug.
- Direct3D 12's setting to compile shaders asynchronously skips draws meanwhile. Direct3D 11 never does, so a new shader can cause a pause instead.

## GeForce GTX 570

Fermi has feature level 11_0 and shader model 5.0, and the backend uses nothing more by default. These are the open risks:

1. **512 MB buffer.** Guest memory is mirrored in one 512 MB buffer. Direct3D 11 only guarantees the larger of 128 MB and a quarter of video memory, which is 320 MB for this card. The driver may allow it anyway. If not, the backend reports an error at startup, and the mirror will have to be split. The [GPU self test](D3D11_TESTING.md) shows it immediately.
2. **Memory.** That buffer is 40% of the 1280 MB. 1× scale is the realistic target. `d3d11_memory_budget_mb` is for trying it on another GPU, but it only limits textures: it doesn't make allocations fail as a full card would.
3. **Drivers.** The last ones for this card are from 2018, and it isn't supported by Windows 11 drivers.
4. **Speed.** Stencil transfers take eight passes, and vertex shader export runs as compute.

## Measuring

- Byte counts in the statistics are what was asked from Direct3D, not PCI Express traffic.
- `gpu_ms` is the time between timestamps around a frame, not the busy time of the GPU.
- Guest frames per second and displayed frames per second are different things.
