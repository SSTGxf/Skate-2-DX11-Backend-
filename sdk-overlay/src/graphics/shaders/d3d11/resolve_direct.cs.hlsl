/**
 * @file        graphics/shaders/d3d11/resolve_direct.cs.hlsl
 * @brief       Resolves a render target to the guest memory without the EDRAM buffer
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * The usual way is two dispatches: all samples to the EDRAM buffer, then the needed ones from
 * it to the guest memory. If one render target has everything a resolve reads, laid out the
 * same way, the samples can be loaded from it directly. The conversions are the same ones, by
 * the same code (Xenia's resolve_fast_32bpp and resolve_full_32bpp), so is the result.
 *
 * Defined by the compile script:
 * SOURCE_*   - the format of the source
 * SOURCE_MS  - whether the source is multisampled
 * FAST       - copying the bits of one sample, otherwise converting with averaging
 * XE_RESOLVE_RESOLUTION_SCALED
 *
 * The format in the resolve must be that of the source, so there are no branches for others.
 */

#include "sm50.hlsli"

#include "xenia/gpu/shaders/endian.xesli"
#include "xenia/gpu/shaders/pixel_formats.xesli"
#include "xenia/gpu/shaders/resolve.xesli"

cbuffer xe_resolve_direct : register(b1) {
  // Of the first pixel of the resolve in the source, on the host.
  uint2 xe_direct_source_offset;
  // 4 bits of the host sample index for each guest one.
  uint xe_direct_sample_map;
};

#if SOURCE_MS
  #define SOURCE_TEXTURE Texture2DMS
  #define LOAD(source, position, guest_sample) \
      source.Load(int2(position), int((xe_direct_sample_map >> ((guest_sample) * 4u)) & 15u))
#else
  #define SOURCE_TEXTURE Texture2D
  #define LOAD(source, position, guest_sample) source.Load(int3(position, 0))
#endif

#if SOURCE_D24S8
  SOURCE_TEXTURE<float> xe_source : register(t0);
  SOURCE_TEXTURE<uint2> xe_source_stencil : register(t1);
#elif SOURCE_UINT2
  SOURCE_TEXTURE<uint2> xe_source : register(t0);
#elif SOURCE_UINT1
  SOURCE_TEXTURE<uint> xe_source : register(t0);
#else
  SOURCE_TEXTURE<float4> xe_source : register(t0);
#endif
RWBuffer<uint4> xe_resolve_dest : register(u0);

// To the representation in the EDRAM, like when dumping.
uint LoadPacked(uint2 position, uint guest_sample) {
#if SOURCE_D24S8
  return (uint(round(LOAD(xe_source, position, guest_sample) * float(0xFFFFFF))) << 8u) |
         LOAD(xe_source_stencil, position, guest_sample).g;
#elif SOURCE_UINT2
  uint2 value = LOAD(xe_source, position, guest_sample);
  return value.x | (value.y << 16u);
#elif SOURCE_UINT1
  return LOAD(xe_source, position, guest_sample);
#elif SOURCE_2_10_10_10
  uint4 value = uint4(LOAD(xe_source, position, guest_sample) *
                      float4(1023.0f, 1023.0f, 1023.0f, 3.0f) + 0.5f);
  return value.r | (value.g << 10u) | (value.b << 20u) | (value.a << 30u);
#else
  uint4 value = uint4(LOAD(xe_source, position, guest_sample) * 255.0f + 0.5f);
  return value.r | (value.g << 8u) | (value.b << 16u) | (value.a << 24u);
#endif
}

uint4 LoadPacked4(uint2 position, uint guest_sample) {
  return uint4(LoadPacked(position, guest_sample),
               LoadPacked(position + uint2(1u, 0u), guest_sample),
               LoadPacked(position + uint2(2u, 0u), guest_sample),
               LoadPacked(position + uint2(3u, 0u), guest_sample));
}

void FillHalfPixelOffset(XeResolveInfo resolve_info, uint pixel_x, inout uint4 packed) {
#ifdef XE_RESOLVE_RESOLUTION_SCALED
  [branch] if (pixel_x == 0u && resolve_info.half_pixel_offset_fill_source.x != 0u) {
    if (resolve_info.half_pixel_offset_fill_source.x >= 2u) {
      if (resolve_info.half_pixel_offset_fill_source.x >= 3u) {
        packed.z = packed.w;
      }
      packed.y = packed.z;
    }
    packed.x = packed.y;
  }
#endif
}

#if !FAST
void AddSamples(uint2 position, uint guest_sample, uint format, inout float4 pixels[4]) {
  float4 samples[4];
  XeResolveUnpack32bpp4Samples(LoadPacked4(position, guest_sample), format, samples[0],
                               samples[1], samples[2], samples[3]);
  [unroll] for (uint i = 0u; i < 4u; ++i) {
    pixels[i] += samples[i];
  }
}
#endif

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) {
  XeResolveInfo resolve_info = XeResolveGetInfo();
#if SOURCE_UINT2
  resolve_info.edram_format =
      resolve_info.edram_format == kXenosColorRenderTargetFormat_16_16
          ? kXenosColorRenderTargetFormat_16_16
          : kXenosColorRenderTargetFormat_16_16_FLOAT;
#elif SOURCE_UINT1
  resolve_info.edram_format = kXenosColorRenderTargetFormat_32_FLOAT;
#elif SOURCE_2_10_10_10
  resolve_info.edram_format = kXenosColorRenderTargetFormat_2_10_10_10;
#elif SOURCE_8_8_8_8
  resolve_info.edram_format = kXenosColorRenderTargetFormat_8_8_8_8;
#endif
#if FAST
  const uint pixels_per_thread_log2 = 3u;
#else
  const uint pixels_per_thread_log2 = 2u;
#endif
  uint2 pixel_index = uint2(thread_id.x << pixels_per_thread_log2, thread_id.y);
  // The group height can't be more than the granularity of resolves.
  [branch] if (pixel_index.x >= resolve_info.width_div_8_scaled << 3u) {
    return;
  }
  uint2 position =
      uint2(pixel_index.x, max(pixel_index.y, resolve_info.half_pixel_offset_fill_source.y)) +
      xe_direct_source_offset;
  uint first_sample = XeResolveFirstSampleIndex(resolve_info.sample_select);
  uint dest_address = XeResolveDestPixelAddress(resolve_info, pixel_index, 2u);
#if FAST
  uint4 pixels_0123 = LoadPacked4(position, first_sample);
  uint4 pixels_4567 = LoadPacked4(position + uint2(4u, 0u), first_sample);
  FillHalfPixelOffset(resolve_info, pixel_index.x, pixels_0123);
  XeResolveSwap8PixelsRedBlue32bpp(resolve_info, pixels_0123, pixels_4567);
  xe_resolve_dest[dest_address >> 4u] =
      XeEndianSwap32(pixels_0123, resolve_info.dest_endian_128);
  #ifdef XE_RESOLVE_RESOLUTION_SCALED
    // May be in another group.
    dest_address = XeResolveDestPixelAddress(resolve_info, pixel_index + uint2(4u, 0u), 2u);
  #else
    dest_address += XeResolveLocalXAddressXor(4u, 2u);
  #endif
  xe_resolve_dest[dest_address >> 4u] =
      XeEndianSwap32(pixels_4567, resolve_info.dest_endian_128);
#else
  float4 pixels[4];
  XeResolveUnpack32bpp4Samples(LoadPacked4(position, first_sample), resolve_info.edram_format,
                               pixels[0], pixels[1], pixels[2], pixels[3]);
  float exp_bias = resolve_info.dest_exp_bias_factor;
  #if SOURCE_MS
    [branch] if (resolve_info.sample_select >= kXenosCopySampleSelect_01) {
      exp_bias *= 0.5f;
      AddSamples(position, first_sample + 1u, resolve_info.edram_format, pixels);
      [branch] if (resolve_info.sample_select >= kXenosCopySampleSelect_0123) {
        exp_bias *= 0.5f;
        AddSamples(position, 2u, resolve_info.edram_format, pixels);
        AddSamples(position, 3u, resolve_info.edram_format, pixels);
      }
    }
  #endif
  [unroll] for (uint i = 0u; i < 4u; ++i) {
    pixels[i] *= exp_bias;
    pixels[i] = resolve_info.dest_swap ? pixels[i].bgra : pixels[i];
  }
  uint4 packed = XePack32bpp4Pixels(pixels[0], pixels[1], pixels[2], pixels[3],
                                    resolve_info.dest_format);
  FillHalfPixelOffset(resolve_info, pixel_index.x, packed);
  xe_resolve_dest[dest_address >> 4u] = XeEndianSwap32(packed, resolve_info.dest_endian_128);
#endif
}
