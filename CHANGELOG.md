# Changelog of this fork

The game port itself has its own [release notes](docs/RELEASE_NOTES.md).

## Momentum V2 — Overdrive (experimental)

- Persistent 32-bit tile residency in the existing 10 MiB EDRAM buffer at 1x; dirty-region fallback resolve dumps with safe invalidation.
- Reuse identical transfer/resolve constant maps and adapt read-ahead during upload-heavy frames.
- Separate GTX 570, RDNA2 and auto Overdrive launchers; Momentum and Fidelity presets remain available.
- Portable model tests and Windows image comparison coverage. No physical hardware performance claim. See [Overdrive](docs/D3D11_OVERDRIVE.md).

## Momentum (experimental)

- Opt-in GF110 and RDNA2 policies using the selected adapter's PCI IDs and
  runtime capability checks; original policy remains the default.
- Local EDRAM transfer binding/constant cache, single-flush event queries,
  profile-specific read-ahead and budget-aware memory residency.
- New launchers, policy tests, WARP comparison/debug coverage and benchmark
  configuration metadata. See [Momentum](docs/D3D11_MOMENTUM.md).
- No new physical performance result is claimed.

## v0.3.0, Fidelity (test build)

Not a stable release. Nothing new in it was run in the game yet.

### Added

- Direct3D 11: five more [optimizations](docs/D3D11_OPTIMIZATIONS.md), each with a switch: resolves without the EDRAM buffer, skipping repeated resolves, larger uploads, one buffer for the constants, and creating known pipelines at startup. `v0.2` gives the set of the previous version
- Direct3D 11: [AMD FidelityFX Super Resolution 1.0](docs/FSR.md) for upscaling the finished image to the window, off by default
- The log says what took the time in unusually long frames, and whether an overlay draws anything
- Launchers: GTX 570 v0.2, GTX 570 FSR, DX11 FSR

### Fixed

- Direct3D 11: 4 of every 40 columns were taken from the wrong row when resolving 4x multisampled depth

### Not done

- Internal resolutions between the whole numbers, and so the FSR modes that would make the game faster. [Why](docs/FSR.md#no-fractional-internal-resolution)

Direct3D 12 is unchanged.

## v0.2.0, Fermi (test build)

Not a stable release: only short runs on physical GPUs so far, and the picture was only confirmed in one of them.

### Added

- Direct3D 11: [optimizations](docs/D3D11_OPTIMIZATIONS.md) of the EDRAM transfers, each with a switch, all off by default
- Direct3D 11: choosing the GPU by name, `-AdapterName "GTX 570"`
- Launchers for the GTX 570 with and without the optimizations, and for 2x with them
- **Compare Optimizations.cmd**: finds the fastest set on a GPU without the game, and rejects those changing the picture
- Statistics of avoided copies, separate GPU times, a trace of the EDRAM use, and the commit of the build
- 36 more GPU test scenes, and a test of the tracking against a model of the EDRAM

### Fixed

- Direct3D 11: overlays get the default context state. RivaTuner Statistics Server was loaded, but not visible. **Not confirmed with it yet**
- Direct3D 11: `-AdapterName`, and so the GTX 570 launchers, used the high-performance GPU instead of the named one
- Direct3D 11: resolving the part of a render target after the end of the EDRAM gave zeros
- Direct3D 11: presenting gives overlays the state they expect. For the overlay of MSI Afterburner not showing, to be confirmed

### Changed

- Direct3D 11: checking which stencil passes have an effect needs `--d3d11_gpu_profiling=true`, as the queries took GPU time

Direct3D 12 is unchanged.
