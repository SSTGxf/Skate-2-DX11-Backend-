# Testing the Direct3D 11 backend

## Results so far

| Environment | Test | Result |
| --- | --- | --- |
| Windows Server 2022, Direct3D 11 on WARP, feature level 11_0 | All scenes at 1× and 2×, with and without the [optimizations](D3D11_OPTIMIZATIONS.md) | All pass, the images are identical, and the debug layer reports nothing, apart from pixel shaders writing a color while only depth is drawn, which is allowed and ignored |
| Same, `d3d11_feature_level=max` | 42 scenes at 1× and 2× | All pass |
| Same | Direct3D 11 against Direct3D 12 `rtv`, 1× | No difference beyond the tolerance |
| Same | Shader storage, 1 MB memory budget, window and fullscreen, missing adapter | All pass |
| Same | Exports against the released v0.1.1 runtime, imports of its `skate2.exe` | None removed, all satisfied |
| Same | Package installation and restoration, launchers | All pass |
| Linux, Wine with DXVK on a software Vulkan driver | 42 scenes at 1×, 2×, 3× and 4× | All pass |
| Same | Direct3D 11 against Direct3D 12 `rtv`, 1× | Identical bytes |
| Same | Direct3D 12 before and after this change, `rtv` and `rov`, 37 scenes | Identical images and shader bytecode |

**Not tested:** Direct3D 12 at 2× for comparison and Direct3D 12 `rov` on WARP. Scaling needs tiled resources, which gave wrong results in WARP there, and `rov` timed out. Neither involves the new code. They run on a physical GPU in the self test.

Results of the current version are in the [Actions](https://github.com/SSTGxf/Skate-2-DX11-Backend-/actions) of this repository, where the test package is also built.

The runs of the game are in the [README](../README.md#direct3d-11-test-results), and their logs and statistics in `docs/results`. `scripts/dev/update_results.py` adds new ones.

## What the synthetic tests do

`gpu_backend_test` sends Xbox 360 GPU commands and shaders to the real plugin and checks the guest memory afterwards. It has 79 scenes: clears, primitives, indices, depth and stencil, blending, multiple targets, EDRAM aliasing between formats, wraparound, 2x and 4x MSAA, render to texture, 12 texture formats, tessellation, occlusion queries, vertex coherency, memory export, swaps, and EDRAM contents changing the owner in random sequences. It can write the results to files, and compare those of two backends byte by byte.

`d3d11_unit_test` covers the shader storage (every byte damaged in turn, and truncation), statistics, bytecode conversion and scaled memory.

Run them on your GPU with **GPU Self Test.cmd** in the test package, or from a build:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Bootstrap-Skate2Sdk.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Skate2GpuRuntime.ps1 -Test
```

Add `-Warp` for the software adapter. The game files aren't needed.

## RX 5700 XT procedure

Update the AMD driver first and write down its version. Keep a copy of the `userdata` folder.

### 1. Self test

Run **GPU Self Test.cmd**. Stop here if anything required fails, and send `selftest\reports`.

### 2. First run

1. Run **Install.cmd** and select the game folder.
2. Start **Launch Skate 2 - DX12.cmd** and check that the game works as before. This is the regression check of the new runtime.
3. Start **Launch Skate 2 - DX11 Diagnostics.cmd**. In the newest file in `logs`, check for `graphics backend 'd3d11'` and the RX 5700 XT.
4. Go through: title screen, menus, loading, Free Skate, a pause, an instant replay, a save, quit, and start again.

### 3. Correctness

Compare the same places with DX12 and DX11, at 1× and 2×. Look at shadows, the sky, water, character faces, the HUD, menus, fonts, depth of field in replays, and anything flickering or striped. Take a screenshot of both for each difference.

In the statistics (`logs\performance\gpu-*.json`), these should be zero: `failed_draws` and `memexport_unresolved_draws`. If they aren't, send the log.

### 4. Frame rate modes

With **30** (`-FrameRate original`), **60** and **unlimited**: check that the game's speed, physics and audio are the same as with Direct3D 12. Try Alt+Tab, fullscreen and windowed, and resizing.

### 5. Performance

Follow [benchmarking](BENCHMARKING.md). 1× and 2× are separate results, and so are PCIe Gen3 and Gen2.

### 6. Stability

Play for 60 minutes with DX11 at 60 FPS. Then check that the game exits normally, and that `texture_bytes` and `adapter_memory_used_bytes` in the CSV don't keep growing.

### Pass criteria

| Target | Needed evidence |
| --- | --- |
| Renders correctly | Step 3 without unexplained differences |
| Stable 60 FPS, 1% lows over 50 FPS | At least 3 runs in the same scene |
| 60 minutes without a crash | Step 6 |

These are targets. None is met until measured.

## v0.2.0 on the GTX 570

1. **Install.cmd**, and select the game folder.
2. **Compare Optimizations.cmd**, and type `GTX 570`. No game needed. Send `selftest\reports\optimizations-*\optimizations.json`.
3. **Launch Skate 2 - GTX 570 Baseline.cmd**: skate for 3 minutes.
4. **Launch Skate 2 - GTX 570 Optimized.cmd**: the same route.
5. Send both logs and the JSON and CSV files. If something looks wrong only in the second one, take a screenshot: that's a bug, no matter how fast it is.

## GTX 570 checklist

Do this after the RX 5700 XT.

- [ ] On the 5700 XT, `-FeatureLevel 11_0 -MemoryBudgetMB 1280` at 1×: `texture_bytes` settles and the frame rate holds
- [ ] Self test on the GTX 570, with `-SkipD3D12` if Direct3D 12 fails there
- [x] The 512 MB buffer is created
- [x] `native_2x_msaa` (true) and `dedicated_video_memory_mb` (1233) recorded from the JSON
- [ ] The game at 1× and 30 FPS, then 60 FPS
- [x] `adapter_memory_used_bytes` stays below `adapter_memory_budget_bytes` at 1× (952 of 1099 million, 2.5 minutes)
- [ ] PCIe Gen2 runs with `-PcieSetting Gen2`

## What to send

`selftest\reports`, the newest log, `logs\performance\gpu-*.json`, screenshots, the driver version and which launcher. Remove personal paths. Don't send game files or saves.
