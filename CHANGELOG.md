# Changelog of this fork

The game port itself has its own [release notes](docs/RELEASE_NOTES.md).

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
