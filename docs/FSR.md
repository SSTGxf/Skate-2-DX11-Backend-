# FSR 1.0 with Direct3D 11

**State: test build, off by default.** Checked against AMD's own shader, but never run in the game or on a physical GPU.

AMD FidelityFX Super Resolution 1.0 here is for **presentation only**: the game draws in the same resolution as before, and FSR replaces the bilinear filter that stretches the finished image to the screen. The picture gets sharper edges. **It doesn't raise the frame rate.** It costs a little GPU time, which the statistics measure.

This isn't an official AMD integration, and AMD doesn't list Fermi GPUs such as the GTX 570 as supported.

## Using it

| | Launcher |
| --- | --- |
| GTX 570 | Launch Skate 2 - GTX 570 FSR.cmd |
| RX 5700 XT, or the default GPU | Launch Skate 2 - DX11 FSR.cmd |

Or with `Launch-Skate2.ps1 -Backend d3d11`:

| Option | Setting | |
| --- | --- | --- |
| `-Fsr` | `d3d11_fsr` | On. Off without it |
| `-FsrSharpness 0.2` | `d3d11_fsr_sharpness` | 0 is the sharpest, 2 the softest. Each 1 halves the sharpening |
| `-NoRcas` | `d3d11_fsr_rcas` | Only the upscaling, no sharpening |
| `-FsrPath` | `d3d11_fsr_path` | `pixel` (default), `compute`, or `compute16` with 16×16 groups. The result is the same up to rounding |

When it's in use, the log has a line starting with `FSR 1.0 from`, with both sizes and the ratio. If it can't be used, the log has the reason, and the image is scaled with the bilinear filter.

## Presets

AMD's presets are ratios between the output and the rendered size. The game draws 1280×720 at 1×, so here the screen decides which one it is:

| Preset | Ratio | Output it corresponds to at 1× |
| --- | --- | --- |
| Ultra Quality | 1.3× | 1664×936. A 1680×1050 screen is 1.31× |
| Quality | 1.5× | 1920×1080 |
| Balanced | 1.7× | 2176×1224 |
| Performance | 2.0× | 2560×1440 |

There are no launchers with these names, because they couldn't change anything: choosing a preset needs a choice of the internal resolution, see below. At 2×, the game draws 2560×1440, and on a smaller screen there's nothing to upscale, so FSR isn't used.

## How it works

`src/ui/d3d11/d3d11_fsr.cpp`, called by the presenter after gamma and FXAA:

1. **EASU**, the upscaling, to a texture of the size of the output. Over 2×, which is outside of what it's made for, in up to 3 steps.
2. **RCAS**, the sharpening, to the window.

The UI and overlays are drawn afterwards, in the full resolution. It only needs feature level 11_0, shader model 5.0 and 32-bit math.

- **Source:** [GPUOpen-Effects/FidelityFX-FSR](https://github.com/GPUOpen-Effects/FidelityFX-FSR), commit `a21ffb8f6c13233ba336352bdff293894c706575`, version 1.0.2. `ffx_a.h` and `ffx_fsr1.h` are unmodified, in `thirdparty/FidelityFX-FSR` of the SDK.
- **License:** MIT, [included](../packaging/d3d11/FidelityFX-FSR-LICENSE.txt) in the package.
- **Test:** the unit test compares the pixel and both compute versions with AMD's sample shader. The largest difference is 1 of 1,023 steps.

The statistics have `fsr_easu_us`, `fsr_rcas_us` and `fsr_bytes`, and the sizes as `presentation_input_…` and `presentation_output_…`.

## No fractional internal resolution

FSR makes a game faster when the game draws fewer pixels. That needs internal resolutions such as 0.77× or 0.5×, which aren't available. This is why:

1. **The EDRAM tiles.** The Xbox 360's EDRAM consists of tiles of 80×16 samples, and render targets share it by tile. With 64-bit colors and 4× multisampling, a tile is only 20×8 pixels. Every tile needs a whole number of host pixels, or targets sharing memory don't line up. Of 0.50, 0.59, 0.67, 0.77 and 0.85, only 0.50 does. 0.75 would too.
2. **Resolved textures.** Scaled ones are kept in groups of 4×1 blocks times the scale, and the resolve shaders and all texture loading shaders are written for whole numbers. Below 1×, several guest pixels would share one stored pixel. All of these need another version and another memory layout.
3. **Small targets.** The game's bloom and brightness steps go down to very few pixels. Below 1×, a target one pixel wide has no pixel left, and 29×32 isn't a whole number at 0.5× or 0.75×. Such targets would have to stay at 1×, but the scale is one value for everything.
4. **Shared code.** The scale is a whole number in about 200 places, most of them in code that Direct3D 12 and Vulkan also use, including the shader translator. This update must not change Direct3D 12.

A version for 0.5× and 0.75× alone is possible, but it's a separate piece of work: a scale for each render target, and new resolve and texture shaders. Whether it pays off can be seen first by comparing the GPU times at 1× and 2×.

Drawing only to a part of the targets, as some games do, has the same problems, because the game itself calculates texture coordinates and copies with the full sizes.
