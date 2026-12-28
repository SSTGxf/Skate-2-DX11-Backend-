# Benchmarking

For comparing Direct3D 11 with Direct3D 12 on the same PC. Nothing is uploaded.

## One run

From the game folder:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Benchmark-Skate2.ps1 -Backend d3d11 -RenderScale 1 -FrameRate unlimited -Scene "Community Center, standing still" -PcieSetting Gen3
```

The game starts. Get to the scene within 180 seconds of the first frame, stay there for 120 seconds, wait 15 more, and quit. (Statistics are saved every 10 seconds.) Change these with `-StartSeconds` and `-DurationSeconds`. A run that ends early records nothing.

The result is a JSON file in `benchmarks`, with the average, 1% and 0.1% lows, percentiles, GPU times, draws, waits, bytes, PCIe link state, driver and runtime hash. The link state is sampled during the run because idle GPUs lower it.

To list all results and write `benchmarks\summary.csv`:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Compare-Skate2Benchmarks.ps1
```

## Rules

1. Change one thing at a time.
2. Do at least 3 runs of each setting, alternating the backends: 11, 12, 11, 12.
3. Throw away the first run after installing or changing the driver, because shaders are compiled in it.
4. Same place, same camera, same time in the game. Don't touch the controller while measuring.
5. A difference smaller than the range between runs isn't a result.
6. Close other programs. Don't run the diagnostics launcher or an overlay for the numbers.
7. For how fast the backends are, use `unlimited`. For how smooth they are, use `60`.

## Matrix

| GPU | Backend | Scale | Frame rate | PCIe | Average | 1% low | Runs |
| --- | --- | --- | --- | --- | --- | --- | --- |
| RX 5700 XT | DX12 | 1× | unlimited | Gen3 | | | |
| RX 5700 XT | DX11 | 1× | unlimited | Gen3 | | | |
| RX 5700 XT | DX12 | 2× | unlimited | Gen3 | | | |
| RX 5700 XT | DX11 | 2× | unlimited | Gen3 | | | |
| RX 5700 XT | DX12 | 1× | unlimited | Gen2 | | | |
| RX 5700 XT | DX11 | 1× | unlimited | Gen2 | | | |
| RX 5700 XT | DX12 | 2× | unlimited | Gen2 | | | |
| RX 5700 XT | DX11 | 2× | unlimited | Gen2 | | | |
| GTX 570 | DX11 | 1× | unlimited | Gen2 | | | |

Repeat for `original` (30 FPS) and `60`. Empty means not measured.

PCIe Gen2 is set in the BIOS, for the slot. Check `PcieLinksDuringRun` in the results: it must say 2 during the run.

## Optimizations (v0.2.0)

Without the game, on any GPU, in a few minutes: **Compare Optimizations.cmd** in the test package. It rejects every set of [optimizations](D3D11_OPTIMIZATIONS.md) that changes a test image, and ranks the others by GPU time. From a console: `scripts\Search-Skate2Optimizations.ps1 -AdapterName "GTX 570"`. The winner is a candidate for the game, not a result.

In the game: the same route, camera, resolution, clocks and length for all runs, at least 3 minutes of skating after loading, and no other program using the GPU. Alternate between the two of a pair, and repeat 3 times.

| # | GPU | `-Optimizations` | Launcher or command |
| --- | --- | --- | --- |
| 1 | GTX 570 | `none` | Launch Skate 2 - GTX 570 Baseline.cmd |
| 2 | GTX 570 | `lazy,clear,known` | command below |
| 3 | GTX 570 | `overwrite` | command below |
| 4 | GTX 570 | `lazy` | command below |
| 5 | GTX 570 | `lazy,stencil,known` | command below |
| 6 | GTX 570 | `resolve` | command below |
| 7 | GTX 570 | `all` | Launch Skate 2 - GTX 570 Optimized.cmd |
| 8 | RX 5700 XT | `none` | Launch Skate 2 - DX11.cmd |
| 9 | RX 5700 XT | `all` | Launch Skate 2 - DX11 Optimized.cmd |
| 10 | RX 5700 XT | Direct3D 12 | Launch Skate 2 - DX12.cmd |

Start with 1 and 7. The rest is for finding out where the difference comes from.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Launch-Skate2.ps1 -Backend d3d11 -AdapterName "GTX 570" -RenderScale 1 -FrameRate unlimited -Telemetry -Optimizations "lazy,stencil,known"
```

## v0.3.0

Same rules. All with `Launch-Skate2.ps1 -Backend d3d11 -FrameRate unlimited -Telemetry`, plus:

| # | GPU | Options | Launcher |
| --- | --- | --- | --- |
| 1 | GTX 570, 1× | `-Optimizations none` | GTX 570 Baseline |
| 2 | GTX 570, 1× | `-Optimizations v0.2` | GTX 570 v0.2 |
| 3 | GTX 570, 1× | `-Optimizations v0.2,direct` | |
| 4 | GTX 570, 1× | `-Optimizations v0.2,direct,repeat` | |
| 5 | GTX 570, 1× | `-Optimizations v0.2,cbuffers` | |
| 6 | GTX 570, 1× | `-Optimizations v0.2,readahead,prewarm` | |
| 7 | GTX 570, 1× | `-Optimizations all` | GTX 570 Optimized |
| 8 | GTX 570, 1× | `-Optimizations all -Fsr` | GTX 570 FSR |
| 9 | GTX 570, 1× | `-Optimizations all -Fsr -NoRcas` | |
| 10 | GTX 570, 1× | `-Optimizations all -Fsr -FsrPath compute` | |
| 11 | RX 5700 XT, 2× | none | DX11 |
| 12 | RX 5700 XT, 2× | `-Optimizations v0.2` | |
| 13 | RX 5700 XT, 2× | `-Optimizations all` | DX11 Optimized |
| 14 | RX 5700 XT, 1× | `-Optimizations all -Fsr` | DX11 FSR |
| 15 | RX 5700 XT, 2× | Direct3D 12 | DX12 |

The two that matter most: 2 against 7, for at least 10 minutes each. Run 7 twice first, because `prewarm` only helps from the second session. FSR can't make the game faster, so 8 to 10 are about its cost and the picture. No row has a result yet.

## What the numbers are

- **Guest frames** are what the game rendered. The 1% low is the average of the slowest 1% of frames, not the 99th percentile, which is listed separately.
- **Displayed frames** need [PresentMon](https://github.com/GameTechDev/PresentMon): add `-PresentMon` and the path of its executable. CapFrameX, RTSS and Afterburner see normal Direct3D 11 presents too.
- **Bytes** are what was asked from the graphics API. They're estimates of the bus load, not measured traffic. GPU-Z's bus load sensor measures it.
- **With Direct3D 12**, only frame times, draws, readback and frame queue waits and readback bytes are counted. Its zeros elsewhere mean "not measured".

## Earlier Direct3D 12 logs

| | Run 001 | Run 002 |
| --- | --- | --- |
| Settings | 60 FPS, 1× | unlimited, 2× |
| Idle-clean checks | 18,000 | 18,000 |
| Waits | 173 | 272 |
| Total wait | 1,247.6 ms | 1,185.5 ms |
| Per wait | 7.21 ms | 4.36 ms |

These are from startup, and more than one setting differs between them. They don't show an improvement, or that these waits limit the frame rate. Run 002 also created 114 pipelines in 18.5 s, which is a startup cost.

## Finding what limits the frame rate

The statistics of Direct3D 11 also tell where the time of the thread that processes the game's GPU commands goes. Per frame, in nanoseconds:

| Column | Time |
| --- | --- |
| `guest_wait_ns` | Waiting for the game: its commands, or its own synchronization |
| `draw_cpu_ns` | Processing draws, including the Direct3D driver and `rt_transfer_cpu_ns` |
| `resolve_cpu_ns`, `swap_cpu_ns` | Resolves, and the end of the frame |
| `frame_queue_wait_us` (microseconds) | Waiting for the GPU. Usually within `draw_cpu_ns` too |

Of the GPU time, `gpu_transfer_ms` is moving data between render targets that share EDRAM, and `gpu_resolve_ms` is copying them to memory. `stencil_passes_used` of `stencil_passes` had any effect (11_0 only). The rest of `gpu_ms` is mostly the draws of the game. `gpu_ms` also includes any time in which the GPU waits for the CPU.

A high `draw_cpu_ns` without the queue wait means that the CPU or the driver is the limit. A high `frame_queue_wait_us` means the GPU. Drivers can also wait for the GPU in other places, so if the frame rate hardly depends on the number of draws, it's the GPU too. Use the unlimited mode for this: the 60 FPS mode rounds slow frames down to 30 FPS.

`gpu_backend_test.exe --test_backend=d3d11 --test_draw_benchmark=200` measures the CPU cost of draws without the game.
