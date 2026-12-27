# Proposing the backend to the ReXGlue SDK

Notes for a future pull request. None has been opened, and none should be without the repository owner's approval.

## What would be proposed

The backend is built from ReXGlue v0.10.0 (`f5337cdc`) with this port's earlier patches. Apply it to a checkout with `scripts/Apply-Skate2SdkPatches.ps1`.

| Order | Change | Files | Depends on |
| --- | --- | --- | --- |
| 1 | Shader model 5.0 output in the DXBC translator | `format/dxbc.h`, `dxbc_translator*` | - |
| 2 | Hooks: CPU-visible synchronization, texture memory budget | `command_processor.*`, `texture/cache.*` | - |
| 3 | GPU statistics | `gpu_telemetry.*` | - |
| 4 | Direct3D 11 provider, presenter and UI drawer | `ui/d3d11` | - |
| 5 | Direct3D 11 backend | `graphics/d3d11`, `bytecode/d3d11_5_0` | 1, 2, 3, 4 |
| 6 | `gpu_backend` setting and plugin selection | `gpu_plugin_loader.cpp`, `plugin_main.cpp` | 5 |
| 7 | GPU tests | `tests/gpu` | - |
| 8 | Statistics in the Direct3D 12 backend | `d3d12/command_processor.*` | 3, and the port's idle-clean patch |

Part 7 is useful alone: it works for any backend, and needs no game.

## Interface

- `REXGLUE_USE_D3D11` in CMake, on by default on Windows, and `REX_HAS_D3D11`.
- `kGpuPluginAbiVersion` stays 1. The plugin's exports are the same. The backend name `d3d11` is new.
- Two virtual functions were added to classes inside the plugin. None were added to interfaces that applications use.
- `rexruntime` gains exports and loses none.

## Dependencies

None were added. `d3d11.dll` and `dxgi.dll` are loaded when the backend starts.

## Feature matrix

| Feature | Direct3D 12 `rov` | Direct3D 12 `rtv` | Direct3D 11 |
| --- | --- | --- | --- |
| Minimum level | 11_0 with ROV | 11_0 | 11_0 |
| EDRAM ownership and aliasing | Exact | Host targets | Host targets |
| 2x MSAA | Yes | Native or emulated | Native or emulated |
| Resolution scale | Tiled resources | Tiled resources | Ordinary buffers |
| Vertex memory export | Yes | Yes | By compute |
| Pixel memory export | Yes | Yes | Known ranges only |
| Domain shader export | Yes | Yes | No |
| Tessellation, occlusion queries | Yes | Yes | Yes |
| Asynchronous pipelines | Yes, skips draws | Yes, skips draws | No |
| Persistent shaders | Yes | Yes | Yes, own format |

## Licensing

Everything in `sdk-overlay` and the patch is under the SDK's BSD license. Files derived from ShiftGlue say so. Its author should be credited in a pull request, and asked first. The Shift and Catalyst ports are GPL and nothing was copied from them.

## Before proposing

- [ ] Tested on AMD, NVIDIA and Intel GPUs
- [ ] Tested with Skate 2 and at least one more game
- [ ] Rebased on the current SDK
- [ ] The Direct3D 12 output is still identical with the GPU tests
- [ ] Split as in the table above, without this port's scripts
