/**
 * @file        ui/shaders/d3d11/fsr.hlsl
 * @brief       AMD FidelityFX Super Resolution 1.0 for the shader model 5.0
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * The algorithm is AMD's own code, unmodified, with 32-bit floats. Here's only what passes the
 * pixels to it and from it.
 */

cbuffer xe_fsr_constants : register(b0) {
  // From FsrEasuCon.
  uint4 easu_const_0;
  uint4 easu_const_1;
  uint4 easu_const_2;
  uint4 easu_const_3;
  // From FsrRcasCon.
  uint4 rcas_const;
  // Of the image in the destination. May be negative.
  int2 output_offset;
  uint2 output_size;
};

Texture2D<float4> source : register(t0);
SamplerState linear_clamp : register(s0);

#define A_GPU 1
#define A_HLSL 1
#include "../../../../thirdparty/FidelityFX-FSR/ffx-fsr/ffx_a.h"

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return source.GatherRed(linear_clamp, p); }
AF4 FsrEasuGF(AF2 p) { return source.GatherGreen(linear_clamp, p); }
AF4 FsrEasuBF(AF2 p) { return source.GatherBlue(linear_clamp, p); }

#define FSR_RCAS_F 1
// Outside, it's black like in AMD's sample, so the pixels on the edge aren't sharpened.
AF4 FsrRcasLoadF(ASU2 p) { return source.Load(int3(p, 0)); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}

#include "../../../../thirdparty/FidelityFX-FSR/ffx-fsr/ffx_fsr1.h"

float3 Easu(uint2 position) {
  float3 color;
  FsrEasuF(color, position, easu_const_0, easu_const_1, easu_const_2, easu_const_3);
  return color;
}

// The viewport is the rectangle of the output.
float4 fullscreen_vs(uint id : SV_VertexID) : SV_Position {
  return float4(id == 1u ? 3.0f : -1.0f, id == 2u ? -3.0f : 1.0f, 0.0f, 1.0f);
}

float4 easu_ps(float4 position : SV_Position) : SV_Target {
  return float4(Easu(uint2(int2(position.xy) - output_offset)), 1.0f);
}

float4 rcas_ps(float4 position : SV_Position) : SV_Target {
  float3 color;
  FsrRcasF(color.r, color.g, color.b, uint2(int2(position.xy) - output_offset), rcas_const);
  return float4(color, 1.0f);
}

float4 copy_ps(float4 position : SV_Position) : SV_Target {
  return float4(source.Load(int3(int2(position.xy) - output_offset, 0)).rgb, 1.0f);
}

#ifdef GROUP_SIZE
RWTexture2D<unorm float4> destination : register(u0);

[numthreads(GROUP_SIZE, GROUP_SIZE, 1)]
void easu_cs(uint3 position : SV_DispatchThreadID) {
  [branch] if (all(position.xy < output_size)) {
    destination[position.xy] = float4(Easu(position.xy), 1.0f);
  }
}
#endif
