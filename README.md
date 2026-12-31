# Skate 2 PC

A community Windows port of the Xbox 360 version of **Skate 2**, built with [ReXGlue](https://github.com/rexglue/rexglue-sdk).

**[Download Skate 2 PC for Windows](https://github.com/christianortel/skate2-recompile-pc/releases/latest)** — a compiled player package. No compiler or development tools are needed to play.

> **This fork adds an experimental Direct3D 11 backend** for older GPUs (feature level 11_0), beside Direct3D 12. It passes synthetic GPU tests, and has run the game on a Radeon RX 5700 XT and a GeForce GTX 570, but it's **not finished**: see the [results](#direct3d-11-test-results). Most of the game hasn't been checked. See [the backend](docs/D3D11_BACKEND.md), [how to test it](docs/D3D11_TESTING.md) and [its known issues](docs/D3D11_KNOWN_ISSUES.md). The Windows test package is the **Skate2-DX11-Test-Windows-x64** artifact of the latest [GPU runtime](https://github.com/SSTGxf/Skate-2-DX11-Backend-/actions/workflows/gpu-runtime.yml) run (needs a GitHub sign-in). For playing, use the original project's release below, which has Direct3D 12 only.

## Direct3D 11 test results

Every run of the game so far, newest first, on one PC running Windows 11. **Target: a steady 60 FPS in gameplay with 1% lows over 50 on the RX 5700 XT. Not reached yet.**

<!-- results:begin -->
| Run | GPU | API, scale, mode | Average FPS | Gameplay FPS (1% low) | Build | Notes | Files |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 2026-12-27 22:29 | GTX 570 | DX11, 1×, unlimited | 45.1 | **44.1** (12.2) | 3e2a516 | **All optimizations on**, 70 seconds, picture reported as fine, but the RTSS overlay not visible. EDRAM transfers 1.3 ms instead of 39, 6,300 tiles per frame instead of 46,000. The 1% low includes two pauses of 0.36 and 0.52 s | [log](docs/results/20261227-2229-dx11.log), [stats](docs/results/20261227-2229-dx11.json), [frames](docs/results/20261227-2229-dx11.csv.gz) |
| 2026-12-27 22:27 | RX 5700 XT | DX11, 1×, unlimited | 135.8 | **58.9** (23.9) | 3e2a516 | All optimizations on, 1 minute. EDRAM transfers 0.8 ms in gameplay. Meant for the GTX 570, but the launcher took this GPU (fixed) | [log](docs/results/20261227-2227-dx11.log), [stats](docs/results/20261227-2227-dx11.json), [frames](docs/results/20261227-2227-dx11.csv.gz) |
| 2026-12-27 22:23 | GTX 570 | DX11, 1×, unlimited | 15.2 | **15.5** (5.5) | 3e2a516 | v0.2.0 baseline, optimizations off. EDRAM transfers take 39 of 64 ms of the GPU time, 46,000 tiles per frame | [log](docs/results/20261227-2223-dx11.log), [stats](docs/results/20261227-2223-dx11.json), [frames](docs/results/20261227-2223-dx11.csv.gz) |
| 2026-12-27 22:22 | RX 5700 XT | DX11, 2×, unlimited | 71.2 | - | 3e2a516 | v0.2.0 with the optimizations off, only 20 seconds | [log](docs/results/20261227-2222-dx11.log), [stats](docs/results/20261227-2222-dx11.json), [frames](docs/results/20261227-2222-dx11.csv.gz) |
| 2026-12-27 18:41 | RX 5700 XT | DX11, 2×, unlimited | 61.3 | **48.4** (25.7) | 906cfb4 | Longest run so far, 4.5 minutes. The build is known from its stencil scan setting, so it's not the latest one. Moving EDRAM contents took 7.3 of 20.5 ms of the GPU time in gameplay | [log](docs/results/20261227-1841-dx11.log), [stats](docs/results/20261227-1841-dx11.json), [frames](docs/results/20261227-1841-dx11.csv.gz) |
| 2026-12-27 18:02 | GTX 570 | DX11, 1×, unlimited | 14.5 | **13.8** (4.9) | 906cfb4 | No hang, driver 391.35. Stencil scan on, which makes it slower. 45 of 67 ms are transfers between render targets | [log](docs/results/20261227-1802-dx11.log), [stats](docs/results/20261227-1802-dx11.json), [frames](docs/results/20261227-1802-dx11.csv.gz) |
| 2026-12-27 17:57 | GTX 570 | DX11, 1×, unlimited | not recorded | - | 906cfb4 | **GPU hang** after 3 s, driver 388.13, reported as overclocked. Stencil scan on | [log](docs/results/20261227-1757-dx11.log) |
| 2026-12-27 17:56 | GTX 570 | DX11, 1×, unlimited | 24.2 | - | 906cfb4 | **GPU hang** after 16 s, driver 388.13, reported as overclocked. Never left the menus. Stencil scan on | [log](docs/results/20261227-1756-dx11.log), [stats](docs/results/20261227-1756-dx11.json), [frames](docs/results/20261227-1756-dx11.csv.gz) |
| 2026-12-27 17:55 | GTX 570 | DX11, 1×, unlimited | 17.0 | - | 906cfb4 | **GPU hang** after 20 s, driver 388.13, reported as overclocked. Never left the menus. Stencil scan on | [log](docs/results/20261227-1755-dx11-40.log), [stats](docs/results/20261227-1755-dx11-40.json), [frames](docs/results/20261227-1755-dx11-40.csv.gz) |
| 2026-12-27 17:55 | RX 5700 XT | DX11, 2×, unlimited | not recorded | - | 906cfb4 | Only 8 seconds, to the first menu | [log](docs/results/20261227-1755-dx11.log) |
| 2026-12-27 16:58 | GTX 570 | DX11, 1×, unlimited | 16.2 | **16.2** (8.2) | 538262f | First run on this GPU, driver 388.13. Uses 947 of 1,233 MB. Limited by the GPU, also in menus | [log](docs/results/20261227-1658-dx11.log), [stats](docs/results/20261227-1658-dx11.json), [frames](docs/results/20261227-1658-dx11.csv.gz) |
| 2026-12-27 16:44 | RX 5700 XT | DX11, 2×, unlimited | 58.7 | **50.6** (30.6) | 538262f | Picture reported as perfect, with MSI Afterburner running. Limited by the CPU in gameplay | [log](docs/results/20261227-1644-dx11.log), [stats](docs/results/20261227-1644-dx11.json), [frames](docs/results/20261227-1644-dx11.csv.gz) |
| 2026-12-27 16:37 | RX 5700 XT | DX11, 1×, 60 FPS | 33.4 | **29.3** (17.3) | 7bb5ab1 |  | [log](docs/results/20261227-1637-dx11.log), [stats](docs/results/20261227-1637-dx11.json), [frames](docs/results/20261227-1637-dx11.csv.gz) |
| 2026-12-27 16:35 | RX 5700 XT | DX11, 2×, unlimited | not recorded | - | 7bb5ab1 |  | [log](docs/results/20261227-1635-dx11.log) |
| 2026-12-27 15:03 | RX 5700 XT | DX11, 1×, 60 FPS | 35.1 | **28.3** (10.0) | 7bb5ab1 |  | [log](docs/results/20261227-1503-dx11.log), [stats](docs/results/20261227-1503-dx11.json), [frames](docs/results/20261227-1503-dx11.csv.gz) |
| 2026-12-27 15:01 | RX 5700 XT | DX11, 2×, unlimited | not recorded | - | 7bb5ab1 | Overlay and presenting fixed | [log](docs/results/20261227-1501-dx11.log) |
| 2026-12-27 14:39 | RX 5700 XT | DX11, 1×, 60 FPS | 2.8 | - | f68c8bb | Presenting blocked the rendering | [log](docs/results/20261227-1439-dx11.log), [stats](docs/results/20261227-1439-dx11.json), [frames](docs/results/20261227-1439-dx11.csv.gz) |
| 2026-12-27 14:37 | RX 5700 XT | DX11, 2×, unlimited | not recorded | - | f68c8bb | Broken picture with an overlay running | [log](docs/results/20261227-1437-dx11.log) |
| 2026-12-27 10:52 | RX 5700 XT | DX12, 2×, unlimited | not recorded | - | v0.1.1 release | Original runtime. 18.5 s creating pipelines at startup. Reported as slower than DX11, with a lot of stutter | [log](docs/results/20261227-1052-dx12.log) |
| 2026-12-27 10:42 | RX 5700 XT | DX12, 1×, 60 FPS | not recorded | - | v0.1.1 release | Original runtime | [log](docs/results/20261227-1042-dx12.log) |
<!-- results:end -->

- **Gameplay** is the frames with more than 3,500 draws. Menus have about 1,200. The average is of the whole session, with menus and loading.
- These are play sessions, not controlled benchmarks: the routes and lengths differ. The Direct3D 12 runs didn't record the frame rate, so there's **no measured comparison between the two APIs yet**.
- A 60 FPS mode run drops to 30 whenever frames take slightly more than 16.7 ms.
- `frames` is one row per frame, as compressed CSV. Names of audio devices are removed from the logs. How to read the numbers is in [benchmarking](docs/BENCHMARKING.md).

Synthetic GPU tests, without the game:

| GPU | Result |
| --- | --- |
| Software (WARP), on every push | [Latest runs](https://github.com/SSTGxf/Skate-2-DX11-Backend-/actions/workflows/gpu-runtime.yml), with the test reports as artifacts |
| RX 5700 XT | All required tests passed on 27 December 2026, with an early version |
| GTX 570 | Not run yet |

## Getting started

1. Download **Skate2-PC-v0.1.1-Windows-x64.zip** from [Releases](https://github.com/christianortel/skate2-recompile-pc/releases/latest) and extract the entire ZIP into a writable folder.
2. Run **Import Game Files.cmd** and select your extracted Xbox 360 game folder containing `default.xex` and `data`. This is a one-time copy and verification step.
3. Connect your controller and run **Launch Skate 2.exe**.

If the launcher requests the Microsoft Visual C++ x64 Runtime, open the included **Install Visual C++ Runtime.url**, run Microsoft's installer, then launch again. The [installation guide](docs/INSTALL.md) covers every step, the supported game revision, controls, and troubleshooting.

You will need:

- A Windows 10/11 x64 PC with a Direct3D 12 GPU.
- Windows PowerShell 5.1, included with Windows 10/11; the native launcher uses the existing startup script.
- Your own extracted files from the [supported Xbox 360 game revision](docs/INSTALL.md#supported-game-version).
- A controller. USB DualSense input works directly without DS4Windows; broader controller compatibility is still being tested.

Use the named Windows ZIP under **Releases**. GitHub's **Code → Download ZIP** and the automatically generated **Source code** archives are for developers; they do not contain the player executable.

Original game files are required and are not included or downloaded by this project. An ISO or compressed archive must be extracted before import.

## Features

- Native recompiled CPU code with Direct3D 12 graphics translation.
- Free Skate, campaign gameplay, and instant replay.
- Controller input, selectable audio output, and local saves.
- Unlimited and paced frame-rate options.
- 1× and 2× rendering profiles, with an experimental 4× option.

Use **Launch Skate 2.exe** for the default **2× quality / unlimited FPS** profile. **Launch Skate 2.cmd** remains supported with the same settings. For lower GPU load, use **Launch Skate 2 - 1x Performance.cmd**. Performance depends on hardware, power mode, and scene complexity.

For Armoury Crate, add **Launch Skate 2.exe** as a custom game after completing the desktop import. Keep all package files together. See [Armoury Crate and ROG Ally setup](docs/INSTALL.md#armoury-crate-and-rog-ally); ROG Ally hardware has not been tested. Existing v0.1.0 players can follow the [upgrade steps](docs/INSTALL.md#saves-and-updates) without importing their game again.

Testing includes Free Skate, campaign progression, instant replay, save/reload, Alt-Tab, direct USB DualSense input, and player-package relaunch. An approximately hour-long play session progressed further through the campaign without reported glitches. These results come from one Windows PC; full campaign completion and broader hardware compatibility have not been verified. See [release notes](docs/RELEASE_NOTES.md) and [known issues](docs/KNOWN_ISSUES.md).

## Guides

| Guide | Contents |
| --- | --- |
| [Installation and controls](docs/INSTALL.md) | Game revision, package setup, controller, audio, saves, and troubleshooting |
| [Build from source](docs/BUILD.md) | Tool downloads and numbered build instructions |
| [Display and performance](docs/DISPLAY.md) | Rendering quality, FPS options, monitors, 4K, and ultrawide status |
| [Known issues and roadmap](docs/KNOWN_ISSUES.md) | Current limitations and planned work |
| [How it works](docs/HOW_IT_WORKS.md) | Recompilation approach and project credits |
| [Direct3D 11 backend](docs/D3D11_BACKEND.md) | Settings, architecture and credits |
| [Direct3D 11 optimizations](docs/D3D11_OPTIMIZATIONS.md) | Switches, design, validation |
| [FSR 1.0](docs/FSR.md) | Upscaling with Direct3D 11, and why there's no lower internal resolution |
| [Testing Direct3D 11](docs/D3D11_TESTING.md) | Results, RX 5700 XT procedure, GTX 570 checklist |
| [Direct3D 11 known issues](docs/D3D11_KNOWN_ISSUES.md) | Limits and what isn't verified |
| [Benchmarking](docs/BENCHMARKING.md) | Comparing the backends |
| [Upstream integration](docs/UPSTREAM_INTEGRATION.md) | Notes for proposing the backend to the SDK |

## Reporting a problem

Found a glitch, crash, or installation problem? **[Submit a bug report](https://github.com/christianortel/skate2-recompile-pc/issues/new/choose)** so we can investigate. The form asks for the version, hardware, launcher, location, and steps to reproduce. Screenshots and short clips help. Remove personal paths from logs before sharing; do not upload game files or saves.

## License and credits

Newly authored port code and documentation are [MIT licensed](LICENSE). Dependencies and derived patches retain their respective licenses; see [third-party notices](THIRD_PARTY_NOTICES.md) and [credits](docs/HOW_IT_WORKS.md#credits).

This is an independent fan project, unaffiliated with EA or its licensors. Skate 2 and its original game content belong to their respective rights holders. The project license does not cover the original game, its assets, or generated game-derived code.

## Momentum V2 — Overdrive

[Overdrive](docs/D3D11_OVERDRIVE.md) adds opt-in virtual EDRAM tile residency, constant-map reuse and adaptive upload tuning for GF110 and RDNA2. Use the named Overdrive launchers to test the next runtime against Momentum; physical performance is not yet established.

## Momentum hardware optimization

See [GF110 and RDNA2 hardware policies](docs/D3D11_MOMENTUM.md) for the experimental launchers, switch-by-switch comparison and validation requirements. Existing defaults remain available.
