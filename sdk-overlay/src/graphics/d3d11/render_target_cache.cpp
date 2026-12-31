/**
 * @file        graphics/d3d11/render_target_cache.cpp
 * @brief       Direct3D 11 (feature level 11_0) EDRAM render target cache.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * Based on the host render target path of the Direct3D 12 render target cache
 * (originally from Xenia, Copyright 2022 Ben Vanik, BSD license).
 */

#include <rex/graphics/d3d11/render_target_cache.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/graphics/d3d11/command_processor.h>
#include <rex/graphics/d3d11/draw_coverage.h>
#include <rex/graphics/d3d11/dxbc_shader_model_5_0.h>
#include <rex/graphics/d3d11/dxbc_util.h>
#include <rex/graphics/d3d11/shared_memory.h>
#include <rex/graphics/d3d11/texture_cache.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/math.h>

// Off by default: on the GeForce GTX 570 it made the transfers slower, not faster.
REXCVAR_DEFINE_BOOL(d3d11_stencil_transfer_scan, false, "GPU/D3D11",
                    "Experimental. Without stencil reference output, find out which stencil bits are "
                    "used before transferring stencil between render targets, to skip the passes of "
                    "the others")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(d3d11_contiguous_depth_resolve, true, "GPU/D3D11",
                    "Read the right samples when resolving 4x multisampled depth. The original "
                    "shader, still used in Direct3D 12, takes 4 of every 40 pixels from the row "
                    "below. Disabling this is only for comparing with Direct3D 12")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Off until validated on the hardware, see docs/D3D11_OPTIMIZATIONS.md of the title.
REXCVAR_DEFINE_STRING(d3d11_optimizations, "profile", "GPU/D3D11",
                      "Optional optimizations: residency, overdrive, profile (none with profile off), none, all, or names separated with commas (clear, "
                      "overwrite, lazy, stencil, known, batching, extent, resolve, shaders, "
                      "memory, transfercache, budgetaware, trimtargets, queryflush, resident, resolveconstants, adaptiveupload). A name with a minus is excluded, such as profile,-lazy")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(d3d11_transfer_trace, 0, "GPU/D3D11",
                     "Log everything done with the EDRAM contents in this number of frames, one in "
                     "every 300")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(d3d11_stencil_reference_output, true, "GPU/D3D11",
                    "Transfer stencil in one pass using SV_StencilRef where the device supports it "
                    "(never on Fermi, or in the feature level 11_0 compatibility mode) instead of "
                    "eight passes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::graphics::d3d11 {

using Microsoft::WRL::ComPtr;

// Converted to shader model 5.0 during initialization.
namespace shaders {
#include "../shaders/bytecode/d3d11_5_0/resolve_direct_cs.h"
#include "../shaders/bytecode/d3d12_5_1/host_depth_store_1xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/host_depth_store_2xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/host_depth_store_4xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/passthrough_position_xy_vs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_32bpp_1x2xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_32bpp_1x2xmsaa_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_32bpp_4xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_32bpp_4xmsaa_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_64bpp_1x2xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_64bpp_1x2xmsaa_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_64bpp_4xmsaa_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_fast_64bpp_4xmsaa_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_128bpp_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_128bpp_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_16bpp_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_16bpp_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_32bpp_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_32bpp_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_64bpp_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_64bpp_scaled_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_8bpp_cs.h"
#include "../shaders/bytecode/d3d12_5_1/resolve_full_8bpp_scaled_cs.h"
}  // namespace shaders

namespace {

struct ShaderCode {
  const void* code;
  size_t size;
};
#define XE_SHADER_CODE(name) {shaders::name, sizeof(shaders::name)}
// draw_util::ResolveCopyShaderIndex, [unscaled, scaled].
constexpr ShaderCode kResolveCopyShaders[size_t(draw_util::ResolveCopyShaderIndex::kCount)][2] = {
    {XE_SHADER_CODE(resolve_fast_32bpp_1x2xmsaa_cs),
     XE_SHADER_CODE(resolve_fast_32bpp_1x2xmsaa_scaled_cs)},
    {XE_SHADER_CODE(resolve_fast_32bpp_4xmsaa_cs),
     XE_SHADER_CODE(resolve_fast_32bpp_4xmsaa_scaled_cs)},
    {XE_SHADER_CODE(resolve_fast_64bpp_1x2xmsaa_cs),
     XE_SHADER_CODE(resolve_fast_64bpp_1x2xmsaa_scaled_cs)},
    {XE_SHADER_CODE(resolve_fast_64bpp_4xmsaa_cs),
     XE_SHADER_CODE(resolve_fast_64bpp_4xmsaa_scaled_cs)},
    {XE_SHADER_CODE(resolve_full_8bpp_cs), XE_SHADER_CODE(resolve_full_8bpp_scaled_cs)},
    {XE_SHADER_CODE(resolve_full_16bpp_cs), XE_SHADER_CODE(resolve_full_16bpp_scaled_cs)},
    {XE_SHADER_CODE(resolve_full_32bpp_cs), XE_SHADER_CODE(resolve_full_32bpp_scaled_cs)},
    {XE_SHADER_CODE(resolve_full_64bpp_cs), XE_SHADER_CODE(resolve_full_64bpp_scaled_cs)},
    {XE_SHADER_CODE(resolve_full_128bpp_cs), XE_SHADER_CODE(resolve_full_128bpp_scaled_cs)},
};
constexpr ShaderCode kHostDepthStoreShaders[size_t(xenos::MsaaSamples::k4X) + 1] = {
    XE_SHADER_CODE(host_depth_store_1xmsaa_cs),
    XE_SHADER_CODE(host_depth_store_2xmsaa_cs),
    XE_SHADER_CODE(host_depth_store_4xmsaa_cs),
};
#undef XE_SHADER_CODE

// Shader registers of the constant buffers written here.
enum : uint32_t {
  kSmallConstants0,
  kSmallConstants1,
  kSmallConstants2,
};

constexpr uint32_t kSmallConstantsSize = 16;
#define REX_RESOLVE_DIRECT(speed, source, samples)                                  \
  {{shaders::resolve_direct_##speed##_##source##_##samples##_cs,                    \
    sizeof(shaders::resolve_direct_##speed##_##source##_##samples##_cs)},           \
   {shaders::resolve_direct_##speed##_##source##_##samples##_scaled_cs,             \
    sizeof(shaders::resolve_direct_##speed##_##source##_##samples##_scaled_cs)}}
#define REX_RESOLVE_DIRECT_COLOR(speed, samples)      \
  REX_RESOLVE_DIRECT(speed, 8_8_8_8, samples),        \
      REX_RESOLVE_DIRECT(speed, 2_10_10_10, samples), \
      REX_RESOLVE_DIRECT(speed, uint2, samples), REX_RESOLVE_DIRECT(speed, uint1, samples)
// By [fast][multisampled][DirectSource][scaled].
constexpr ShaderCode kResolveDirectShaders[2][2][5][2] = {
    {{REX_RESOLVE_DIRECT_COLOR(full, 1x), {}}, {REX_RESOLVE_DIRECT_COLOR(full, ms), {}}},
    {{REX_RESOLVE_DIRECT_COLOR(fast, 1x), REX_RESOLVE_DIRECT(fast, d24s8, 1x)},
     {REX_RESOLVE_DIRECT_COLOR(fast, ms), REX_RESOLVE_DIRECT(fast, d24s8, ms)}}};
#undef REX_RESOLVE_DIRECT_COLOR
#undef REX_RESOLVE_DIRECT

constexpr uint32_t kLargeConstantsSize = 64;
static_assert(sizeof(draw_util::ResolveCopyShaderConstants) <= kLargeConstantsSize);

constexpr float kRectangleViewportSize = float(D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);

uint32_t GetDXGIFormatBytesPerSample(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
      return 8;
    default:
      return 4;
  }
}

}  // namespace

D3D11RenderTargetCache::~D3D11RenderTargetCache() { Shutdown(true); }

bool D3D11RenderTargetCache::Initialize() {
  ID3D11Device* device = command_processor_.GetDevice();

  std::string unknown_optimizations;
  optimizations_ =
      Optimizations::Parse(REXCVAR_GET(d3d11_optimizations), &unknown_optimizations,
                           command_processor_.GetD3D11Provider().GetHardwareProfile());
  if (!unknown_optimizations.empty()) {
    REXGPU_ERROR("D3D11RenderTargetCache: Unknown optimizations in d3d11_optimizations: {}",
                 unknown_optimizations);
    return false;
  }
  if (optimizations_.extent) {
    // Of the common code, for not taking the ownership of what's below the drawn rectangle.
    rex::cvar::SetFlagByName("execute_unclipped_draw_vs_on_cpu", "true");
  }
  EdramTracker::Options tracker_options;
  tracker_options.clear = optimizations_.clear;
  tracker_options.overwrite = optimizations_.overwrite;
  tracker_options.lazy = optimizations_.lazy;
  tracker_options.stencil = optimizations_.stencil;
  tracker_options.known = optimizations_.known;
  tracker_options.batching = optimizations_.batching;
  if (tracker_options.Any()) {
    // Not accessible as a base from std::make_unique.
    EdramTracker::Executor& executor = *this;
    tracker_ = std::make_unique<EdramTracker>(tracker_options, executor);
  }
  tracked_render_targets_.assign(1, nullptr);
  trace_frames_remaining_ = uint32_t(std::max(REXCVAR_GET(d3d11_transfer_trace), int32_t(0)));

  // Read once so the shaders and the textures stay consistent within the run.
  gamma_render_target_as_unorm16_ = REXCVAR_GET(gamma_render_target_as_unorm16);
  depth_float24_round_ = REXCVAR_GET(depth_float24_round);
  depth_float24_convert_in_pixel_shader_ = REXCVAR_GET(depth_float24_convert_in_pixel_shader);
  depth_transfer_not_equal_test_ = REXCVAR_GET(depth_transfer_not_equal_test);
  use_stencil_reference_output_ = REXCVAR_GET(d3d11_stencil_reference_output) &&
                                  command_processor_.GetD3D11Provider()
                                      .IsPSSpecifiedStencilReferenceSupported();

  // Check if 2x MSAA is supported (not required on feature level 11_0, unlike
  // 4x) or needs to be emulated with 4x MSAA instead.
  msaa_2x_supported_ = REXCVAR_GET(native_2x_msaa);
  if (msaa_2x_supported_) {
    static const DXGI_FORMAT kRenderTargetFormats[] = {
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_SNORM,
        DXGI_FORMAT_R32G32_FLOAT,       DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
        DXGI_FORMAT_R10G10B10A2_UNORM,  DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_R16G16_FLOAT,       DXGI_FORMAT_R16G16_SNORM,
        DXGI_FORMAT_R32_FLOAT,          DXGI_FORMAT_D24_UNORM_S8_UINT,
        // For ownership transfer.
        DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R16G16_UINT,
        DXGI_FORMAT_R32_UINT,
        // For gamma.
        DXGI_FORMAT_R16G16B16A16_UNORM,
    };
    for (DXGI_FORMAT format : kRenderTargetFormats) {
      if (format == DXGI_FORMAT_R16G16B16A16_UNORM && !gamma_render_target_as_unorm16_) {
        continue;
      }
      UINT quality_levels = 0;
      if (FAILED(device->CheckMultisampleQualityLevels(format, 2, &quality_levels)) ||
          !quality_levels) {
        msaa_2x_supported_ = false;
        break;
      }
    }
    if (!msaa_2x_supported_) {
      REXGPU_WARN(
          "D3D11RenderTargetCache: 2x MSAA is not supported, emulated via top-left and "
          "bottom-right samples of 4x MSAA");
    }
  }

  // EDRAM buffer.
  uint32_t edram_buffer_size =
      xenos::kEdramSizeBytes * (draw_resolution_scale_x() * draw_resolution_scale_y());
  D3D11_BUFFER_DESC buffer_desc = {};
  buffer_desc.ByteWidth = edram_buffer_size;
  buffer_desc.Usage = D3D11_USAGE_DEFAULT;
  buffer_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
  buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
  if (FAILED(device->CreateBuffer(&buffer_desc, nullptr, &edram_buffer_))) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the EDRAM buffer");
    Shutdown();
    return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
  srv_desc.BufferEx.NumElements = edram_buffer_size >> 2;
  srv_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
  bool edram_views_created =
      SUCCEEDED(device->CreateShaderResourceView(edram_buffer_.Get(), &srv_desc, &edram_raw_srv_));
  static const DXGI_FORMAT kUintFormats[] = {DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32G32_UINT,
                                             DXGI_FORMAT_R32G32B32A32_UINT};
  for (uint32_t i = 0; i < 3 && edram_views_created; ++i) {
    D3D11_SHADER_RESOURCE_VIEW_DESC uint_srv_desc = {};
    uint_srv_desc.Format = kUintFormats[i];
    uint_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    uint_srv_desc.Buffer.NumElements = edram_buffer_size >> (2 + i);
    D3D11_UNORDERED_ACCESS_VIEW_DESC uint_uav_desc = {};
    uint_uav_desc.Format = kUintFormats[i];
    uint_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uint_uav_desc.Buffer.NumElements = edram_buffer_size >> (2 + i);
    edram_views_created = SUCCEEDED(device->CreateShaderResourceView(
                              edram_buffer_.Get(), &uint_srv_desc, &edram_uint_srvs_[i])) &&
                          SUCCEEDED(device->CreateUnorderedAccessView(
                              edram_buffer_.Get(), &uint_uav_desc, &edram_uint_uavs_[i]));
  }
  if (!edram_views_created) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the EDRAM buffer views");
    Shutdown();
    return false;
  }

  // Compute shaders.
  std::string conversion_error;
  auto create_compute_shader = [&](const ShaderCode& code, ComPtr<ID3D11ComputeShader>& shader_out,
                                   const char* name) -> bool {
    if (!ConvertDxbcToShaderModel5_0(code.code, code.size, converted_shader_, conversion_error)) {
      REXGPU_ERROR("D3D11RenderTargetCache: Failed to convert the {} shader: {}", name,
                   conversion_error);
      return false;
    }
    if (FAILED(device->CreateComputeShader(converted_shader_.data(),
                                           converted_shader_.size() * sizeof(uint32_t), nullptr,
                                           &shader_out))) {
      REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the {} shader", name);
      return false;
    }
    return true;
  };
  for (size_t i = 0; i < size_t(draw_util::ResolveCopyShaderIndex::kCount); ++i) {
    if (!create_compute_shader(kResolveCopyShaders[i][size_t(IsDrawResolutionScaled())],
                               resolve_copy_shaders_[i],
                               draw_util::resolve_copy_shader_info[i].debug_name)) {
      Shutdown();
      return false;
    }
  }
  contiguous_depth_ = REXCVAR_GET(d3d11_contiguous_depth_resolve);
  if (optimizations_.direct) {
    static_assert(std::size(kResolveDirectShaders[0][0]) == size_t(DirectSource::kCount));
    for (size_t fast = 0; fast < 2; ++fast) {
      for (size_t multisampled = 0; multisampled < 2; ++multisampled) {
        for (size_t source = 0; source < size_t(DirectSource::kCount); ++source) {
          const ShaderCode& shader =
              kResolveDirectShaders[fast][multisampled][source][size_t(IsDrawResolutionScaled())];
          // Without a shader, the usual way is taken.
          if (shader.code && FAILED(device->CreateComputeShader(
                                 shader.code, shader.size, nullptr,
                                 &resolve_direct_shaders_[fast][multisampled][source]))) {
            REXGPU_WARN("D3D11RenderTargetCache: Failed to create a direct resolve shader");
          }
        }
      }
    }
  }
  for (size_t i = 0; i < std::size(kHostDepthStoreShaders); ++i) {
    if (!create_compute_shader(kHostDepthStoreShaders[i], host_depth_store_shaders_[i],
                               "host depth storing")) {
      Shutdown();
      return false;
    }
  }

  // Rectangle drawing.
  if (!ConvertDxbcToShaderModel5_0(shaders::passthrough_position_xy_vs,
                                   sizeof(shaders::passthrough_position_xy_vs), converted_shader_,
                                   conversion_error)) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to convert the rectangle vertex shader: {}",
                 conversion_error);
    Shutdown();
    return false;
  }
  D3D11_INPUT_ELEMENT_DESC input_element_desc = {};
  input_element_desc.SemanticName = "POSITION";
  input_element_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
  input_element_desc.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
  D3D11_BUFFER_DESC vertex_buffer_desc = {};
  vertex_buffer_desc.ByteWidth = kRectangleVertexBufferSize;
  vertex_buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
  vertex_buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  vertex_buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  // The first map discards.
  rectangle_vertex_buffer_position_ = kRectangleVertexBufferSize;
  size_t vs_size = converted_shader_.size() * sizeof(uint32_t);
  if (FAILED(device->CreateVertexShader(converted_shader_.data(), vs_size, nullptr,
                                        &rectangle_vs_)) ||
      FAILED(device->CreateInputLayout(&input_element_desc, 1, converted_shader_.data(), vs_size,
                                       &rectangle_input_layout_)) ||
      FAILED(device->CreateBuffer(&vertex_buffer_desc, nullptr, &rectangle_vertex_buffer_))) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the rectangle drawing objects");
    Shutdown();
    return false;
  }
  BuildConstantColorPixelShader(false, converted_shader_);
  if (FAILED(device->CreatePixelShader(converted_shader_.data(),
                                       converted_shader_.size() * sizeof(uint32_t), nullptr,
                                       &clear_float_ps_))) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the float clear pixel shader");
    Shutdown();
    return false;
  }
  BuildConstantColorPixelShader(true, converted_shader_);
  if (FAILED(device->CreatePixelShader(converted_shader_.data(),
                                       converted_shader_.size() * sizeof(uint32_t), nullptr,
                                       &clear_uint_ps_))) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the uint clear pixel shader");
    Shutdown();
    return false;
  }

  // Constant buffers.
  D3D11_BUFFER_DESC constants_desc = {};
  constants_desc.Usage = D3D11_USAGE_DYNAMIC;
  constants_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  constants_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  constants_desc.ByteWidth = kSmallConstantsSize;
  bool constants_created = true;
  for (ComPtr<ID3D11Buffer>& buffer : constants_small_) {
    constants_created &= SUCCEEDED(device->CreateBuffer(&constants_desc, nullptr, &buffer));
  }
  constants_desc.ByteWidth = kLargeConstantsSize;
  constants_created &= SUCCEEDED(device->CreateBuffer(&constants_desc, nullptr, &constants_large_));
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t stencil_bit[4] = {UINT32_C(1) << i};
    D3D11_BUFFER_DESC stencil_bit_desc = {};
    stencil_bit_desc.ByteWidth = sizeof(stencil_bit);
    stencil_bit_desc.Usage = D3D11_USAGE_IMMUTABLE;
    stencil_bit_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA stencil_bit_data = {};
    stencil_bit_data.pSysMem = stencil_bit;
    constants_created &= SUCCEEDED(
        device->CreateBuffer(&stencil_bit_desc, &stencil_bit_data, &stencil_bit_constants_[i]));
  }
  if (!constants_created) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the constant buffers");
    Shutdown();
    return false;
  }

  if (!use_stencil_reference_output_ && REXCVAR_GET(d3d11_stencil_transfer_scan)) {
    BuildBitTestVertexShader(converted_shader_);
    D3D11_BUFFER_DESC scan_desc = {};
    scan_desc.ByteWidth = 16;
    scan_desc.Usage = D3D11_USAGE_DEFAULT;
    scan_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    scan_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_UNORDERED_ACCESS_VIEW_DESC scan_uav_desc = {};
    scan_uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    scan_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    scan_uav_desc.Buffer.NumElements = 4;
    scan_uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    D3D11_SHADER_RESOURCE_VIEW_DESC scan_srv_desc = {};
    scan_srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    scan_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    scan_srv_desc.BufferEx.NumElements = 4;
    scan_srv_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    if (FAILED(device->CreateVertexShader(converted_shader_.data(),
                                          converted_shader_.size() * sizeof(uint32_t), nullptr,
                                          &stencil_scan_vs_)) ||
        FAILED(device->CreateBuffer(&scan_desc, nullptr, &stencil_scan_buffer_)) ||
        FAILED(device->CreateUnorderedAccessView(stencil_scan_buffer_.Get(), &scan_uav_desc,
                                                 &stencil_scan_uav_)) ||
        FAILED(device->CreateShaderResourceView(stencil_scan_buffer_.Get(), &scan_srv_desc,
                                                &stencil_scan_srv_))) {
      REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the stencil scan objects");
      Shutdown();
      return false;
    }
  }

  // Fixed-function state.
  D3D11_RASTERIZER_DESC rasterizer_desc = {};
  rasterizer_desc.FillMode = D3D11_FILL_SOLID;
  rasterizer_desc.CullMode = D3D11_CULL_NONE;
  rasterizer_desc.DepthClipEnable = TRUE;
  bool states_created =
      SUCCEEDED(device->CreateRasterizerState(&rasterizer_desc, &rasterizer_state_));
  D3D11_DEPTH_STENCIL_DESC depth_stencil_desc = {};
  depth_stencil_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
  depth_stencil_desc.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
  depth_stencil_desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
  depth_stencil_desc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
  depth_stencil_desc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
  depth_stencil_desc.BackFace = depth_stencil_desc.FrontFace;
  states_created &=
      SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &depth_disabled_state_));
  // Stencil bits, setting one bit where the sample isn't discarded.
  depth_stencil_desc.StencilEnable = TRUE;
  for (uint32_t i = 0; i < 8; ++i) {
    depth_stencil_desc.StencilWriteMask = UINT8(1) << i;
    states_created &=
        SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &stencil_bit_states_[i]));
  }
  depth_stencil_desc.StencilWriteMask = UINT8_MAX;
  states_created &=
      SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &stencil_clear_state_));
  depth_stencil_desc.DepthEnable = TRUE;
  depth_stencil_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  states_created &=
      SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &depth_stencil_clear_state_));
  depth_stencil_desc.StencilEnable = FALSE;
  states_created &=
      SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &depth_only_fill_state_));
  // Depth transfers.
  depth_stencil_desc.StencilEnable = use_stencil_reference_output_ ? TRUE : FALSE;
  if (depth_transfer_not_equal_test_) {
    depth_stencil_desc.DepthFunc = D3D11_COMPARISON_NOT_EQUAL;
    // Using ALWAYS for stencil, not NOT_EQUAL, so depth writing is unaffected by
    // stencil being different.
    depth_stencil_desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_REPLACE;
    depth_stencil_desc.BackFace = depth_stencil_desc.FrontFace;
  }
  states_created &=
      SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &depth_transfer_state_));
  depth_stencil_desc.StencilEnable = FALSE;
  states_created &=
      SUCCEEDED(device->CreateDepthStencilState(&depth_stencil_desc, &depth_only_transfer_state_));
  if (!states_created) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the fixed-function state objects");
    Shutdown();
    return false;
  }

  REXGPU_INFO(
      "D3D11RenderTargetCache: host render targets, {}x{} resolution scale, {} 2x MSAA, stencil "
      "transfers in {}, optimizations: {}",
      draw_resolution_scale_x(), draw_resolution_scale_y(),
      msaa_2x_supported_ ? "native" : "emulated",
      use_stencil_reference_output_ ? "one pass (SV_StencilRef)" : "eight passes",
      optimizations_.ToString());

  InitializeCommon();
  return true;
}

void D3D11RenderTargetCache::Shutdown(bool from_destructor) {
  InvalidateRenderTargetBindings();
  std::memset(bound_render_targets_, 0, sizeof(bound_render_targets_));
  // Before the render targets are destroyed.
  tracker_.reset();
  tracked_render_targets_.clear();
  dumped_tiles_ = {};
  resident_edram_.Reset();
  cached_constants_ = {};
  done_resolves_.clear();
  dump_shaders_.clear();
  transfer_shaders_.clear();
  clear_uint_ps_.Reset();
  clear_float_ps_.Reset();
  depth_stencil_clear_state_.Reset();
  stencil_clear_state_.Reset();
  for (auto& state : stencil_bit_states_) {
    state.Reset();
  }
  depth_transfer_state_.Reset();
  depth_only_transfer_state_.Reset();
  depth_only_fill_state_.Reset();
  depth_disabled_state_.Reset();
  rasterizer_state_.Reset();
  rectangle_vertex_buffer_.Reset();
  rectangle_input_layout_.Reset();
  rectangle_vs_.Reset();
  constants_large_.Reset();
  for (auto& buffer : constants_small_) {
    buffer.Reset();
  }
  for (auto& buffer : stencil_bit_constants_) {
    buffer.Reset();
  }
  stencil_scan_vs_.Reset();
  stencil_scan_srv_.Reset();
  stencil_scan_uav_.Reset();
  stencil_scan_buffer_.Reset();
  for (auto& shader : host_depth_store_shaders_) {
    shader.Reset();
  }
  for (auto& shaders_by_samples : resolve_direct_shaders_) {
    for (auto& shaders_by_source : shaders_by_samples) {
      for (auto& shader : shaders_by_source) {
        shader.Reset();
      }
    }
  }
  for (auto& shader : resolve_copy_shaders_) {
    shader.Reset();
  }
  for (uint32_t i = 0; i < 3; ++i) {
    edram_uint_uavs_[i].Reset();
    edram_uint_srvs_[i].Reset();
  }
  edram_raw_srv_.Reset();
  edram_buffer_.Reset();
  if (!from_destructor) {
    ShutdownCommon();
  }
}

bool D3D11RenderTargetCache::Update(bool is_rasterization_done,
                                    reg::RB_DEPTHCONTROL normalized_depth_control,
                                    uint32_t normalized_color_mask, const Shader& vertex_shader) {
  if (!RenderTargetCache::Update(is_rasterization_done, normalized_depth_control,
                                 normalized_color_mask, vertex_shader)) {
    return false;
  }
  RenderTarget* const* render_targets = last_update_accumulated_render_targets();
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    if (render_targets[i]) {
      static_cast<D3D11RenderTarget*>(render_targets[i])->last_used_frame_ = frame_;
    }
  }
  if (tracker_) {
    UpdateTrackedOwners();
    // What the tracker isn't responsible for.
    if (render_targets[0] && !last_update_transfers()[0].empty() &&
        IsHostDepthEncodingDifferent(render_targets[0]->key().GetDepthFormat())) {
      PerformTransfersAndResolveClears(1, render_targets, last_update_transfers(), nullptr,
                                       nullptr, true);
    }
  } else {
    PerformTransfersAndResolveClears(1 + xenos::kMaxColorRenderTargets, render_targets,
                                     last_update_transfers());
  }
  BindRenderTargets();
  return true;
}

void D3D11RenderTargetCache::BeginFrame() {
  RenderTargetCache::BeginFrame();
  ++frame_;
  is_tracing_ = trace_frames_remaining_ && frame_ % 300 == 1;
  if (is_tracing_) {
    --trace_frames_remaining_;
    REXGPU_INFO("EDRAM trace: frame {}", frame_);
  }
  const bool trim_under_pressure = optimizations_.trimtargets && memory_pressure_;
  if ((optimizations_.memory || trim_under_pressure) &&
      frame_ % (trim_under_pressure ? 16 : 64) == 0) {
    DestroyUnusedRenderTargetsIfNeeded();
  }
}

void D3D11RenderTargetCache::DestroyUnusedRenderTargetsIfNeeded() {
  // Long enough for what's used only once in a while, such as when a menu is opened, not to be
  // created again and again.
  const uint64_t unused_frames = optimizations_.trimtargets && memory_pressure_ ? 120 : 1200;
  statistics_.render_targets_destroyed +=
      DestroyUnusedRenderTargets([this, unused_frames](RenderTarget* base_render_target) {
        auto& render_target = *static_cast<D3D11RenderTarget*>(base_render_target);
        if (render_target.last_used_frame_ + unused_frames > frame_ ||
            (tracker_ && tracker_->IsReferenced(render_target.tracked_))) {
          return false;
        }
        if (tracker_) {
          tracker_->RemoveTarget(render_target.tracked_);
          tracked_render_targets_[render_target.tracked_] = nullptr;
        }
        done_resolves_.clear();
        if (optimizations_.selectiveresident) resident_edram_.ForgetSource(&render_target);
        else resident_edram_.Reset();
        for (DumpedTile& tile : dumped_tiles_) {
          if (tile.render_target == &render_target) {
            tile = {};
          }
        }
        for (RenderTarget*& bound_render_target : bound_render_targets_) {
          if (bound_render_target == &render_target) {
            bound_render_target = nullptr;
            InvalidateRenderTargetBindings();
          }
        }
        statistics_.render_target_bytes -= render_target.bytes_;
        REXGPU_INFO("D3D11RenderTargetCache: Destroyed {}, not used for {} frames",
                    render_target.key().GetDebugName(), frame_ - render_target.last_used_frame_);
        return true;
      });
}

void D3D11RenderTargetCache::UpdateTrackedOwners() {
  if (tracked_ownership_change_count_ == ownership_change_count()) {
    return;
  }
  tracked_ownership_change_count_ = ownership_change_count();
  trace_reason_ = "owner";
  ForEachOwnedRange([this](uint32_t start_tiles, uint32_t end_tiles, RenderTarget* owner) {
    auto& render_target = *static_cast<D3D11RenderTarget*>(owner);
    EdramTracker::Target target = render_target.tracked_;
    uint32_t tile = start_tiles;
    while (tile < end_tiles) {
      EdramTracker::Target previous = tracker_->owner(tile);
      uint32_t part_end = tile + 1;
      while (part_end < end_tiles && tracker_->owner(part_end) == previous) {
        ++part_end;
      }
      if (previous != target) {
        if (IsTracing()) {
          REXGPU_INFO("EDRAM trace: owner {}...{} {} <- {}", tile, part_end,
                      render_target.key().GetDebugName(),
                      previous ? tracked_render_targets_[previous]->key().GetDebugName() : "none");
        }
        if (optimizations_.resident) resident_edram_.Invalidate(tile, part_end - tile);
        tracker_->SetOwner(target, tile, part_end);
        ++render_target.content_serial_;
      }
      tile = part_end;
    }
  });
}

void D3D11RenderTargetCache::InvalidateResidentPixels(
    RenderTargetKey key, const EdramTracker::Rectangle& rectangle) {
  if (resident_edram_.Empty()) return;
  if (key.Is64bpp()) {
    resident_edram_.Reset();
    return;
  }
  const uint32_t tile_width =
      xenos::kEdramTileWidthSamples >> uint32_t(key.msaa_samples >= xenos::MsaaSamples::k4X);
  const uint32_t tile_height =
      xenos::kEdramTileHeightSamples >> uint32_t(key.msaa_samples >= xenos::MsaaSamples::k2X);
  resident_edram_.InvalidatePixels(key.base_tiles, key.GetPitchTiles(), tile_width, tile_height,
                                  rectangle.left, rectangle.top, rectangle.right,
                                  rectangle.bottom);
}

void D3D11RenderTargetCache::PrepareDraw(const draw_util::ViewportInfo& viewport,
                                         const draw_util::Scissor& scissor,
                                         reg::RB_DEPTHCONTROL normalized_depth_control,
                                         uint32_t normalized_color_mask,
                                         const Shader& vertex_shader, const Shader* pixel_shader,
                                         D3D11SharedMemory& shared_memory) {
  RenderTarget* const* render_targets = last_update_accumulated_render_targets();
  uint8_t aspects[1 + xenos::kMaxColorRenderTargets] = {};
  uint8_t written[1 + xenos::kMaxColorRenderTargets] = {};
  if (render_targets[0]) {
    if (normalized_depth_control.z_enable) {
      aspects[0] |= EdramTracker::kMain;
      if (normalized_depth_control.z_write_enable) {
        written[0] |= EdramTracker::kMain;
      }
    }
    if (normalized_depth_control.stencil_enable) {
      aspects[0] |= EdramTracker::kStencil;
      written[0] |= EdramTracker::kStencil;
    }
  }
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    if (render_targets[1 + i] && ((normalized_color_mask >> (4 * i)) & 0b1111)) {
      aspects[1 + i] = written[1 + i] = EdramTracker::kMain;
    }
  }
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    if (written[i]) {
      ++static_cast<D3D11RenderTarget*>(render_targets[i])->content_serial_;
    }
  }
  if (!tracker_ && !optimizations_.resident) {
    return;
  }

  // What the host can change.
  EdramTracker::Rectangle touched;
  uint32_t scale_x = draw_resolution_scale_x(), scale_y = draw_resolution_scale_y();
  touched.left = std::max(viewport.xy_offset[0], scissor.offset[0]) / scale_x;
  touched.top = std::max(viewport.xy_offset[1], scissor.offset[1]) / scale_y;
  touched.right = (std::min(viewport.xy_offset[0] + viewport.xy_extent[0],
                            scissor.offset[0] + scissor.extent[0]) +
                   scale_x - 1) /
                  scale_x;
  touched.bottom = (std::min(viewport.xy_offset[1] + viewport.xy_extent[1],
                             scissor.offset[1] + scissor.extent[1]) +
                    scale_y - 1) /
                   scale_y;
  if (optimizations_.resident && !resident_edram_.Empty()) {
    // Scissor alone is conservative even for primitives expanded by the rasterizer.
    const EdramTracker::Rectangle scissor_guest = {
        scissor.offset[0] / scale_x, scissor.offset[1] / scale_y,
        (scissor.offset[0] + scissor.extent[0] + scale_x - 1) / scale_x,
        (scissor.offset[1] + scissor.extent[1] + scale_y - 1) / scale_y};
    for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
      if (written[i]) InvalidateResidentPixels(render_targets[i]->key(), scissor_guest);
    }
  }
  if (!tracker_ || touched.IsEmpty()) return;

  bool is_needed[1 + xenos::kMaxColorRenderTargets] = {};
  bool any_needed = false, any_coverage_useful = false;
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    if (!aspects[i]) {
      continue;
    }
    bool is_coverage_useful;
    is_needed[i] =
        tracker_->NeedsPrepareDraw(static_cast<D3D11RenderTarget*>(render_targets[i])->tracked_,
                                   touched, aspects[i], written[i], is_coverage_useful);
    any_needed |= is_needed[i];
    any_coverage_useful |= is_needed[i] && is_coverage_useful;
  }
  if (!any_needed) {
    return;
  }

  EdramTracker::Rectangle covered;
  OverwrittenOutputs overwritten;
  if (any_coverage_useful || normalized_depth_control.stencil_enable) {
    overwritten = GetOverwrittenOutputs(register_file(), pixel_shader, normalized_depth_control,
                                        normalized_color_mask);
  }
  EdramTracker::Rectangle bounds;
  if ((optimizations_.extent && any_coverage_useful) ||
      (optimizations_.overwrite && (overwritten.color_targets || overwritten.depth_aspects))) {
    // The CPU doesn't see what the GPU has written.
    bool are_vertices_available = true;
    const Shader::ConstantRegisterMap& constant_map = vertex_shader.constant_register_map();
    for (uint32_t i = 0; i < rex::countof(constant_map.vertex_fetch_bitmap); ++i) {
      uint32_t bits_remaining = constant_map.vertex_fetch_bitmap[i];
      uint32_t bit_index;
      while (rex::bit_scan_forward(bits_remaining, &bit_index)) {
        bits_remaining &= ~(uint32_t(1) << bit_index);
        xenos::xe_gpu_vertex_fetch_t fetch = register_file().GetVertexFetch(i * 32 + bit_index);
        are_vertices_available &=
            !shared_memory.IsRangeGpuWritten(fetch.address << 2, fetch.size << 2);
      }
    }
    if (!are_vertices_available ||
        !GetCoveredRectangle(register_file(), memory_, coverage_interpreter_, vertex_shader,
                             covered, bounds)) {
      covered = {};
    } else if (optimizations_.extent) {
      touched.left = std::max(touched.left, bounds.left);
      touched.top = std::max(touched.top, bounds.top);
      touched.right = std::min(touched.right, bounds.right);
      touched.bottom = std::min(touched.bottom, bounds.bottom);
      if (touched.IsEmpty()) {
        return;
      }
    }
    covered.left = std::max(covered.left, touched.left);
    covered.top = std::max(covered.top, touched.top);
    covered.right = std::min(covered.right, touched.right);
    covered.bottom = std::min(covered.bottom, touched.bottom);
  }

  trace_reason_ = "draw";
  if (IsTracing()) {
    REXGPU_INFO("EDRAM trace: draw touching {},{}...{},{}, covering {},{}...{},{}", touched.left,
                touched.top, touched.right, touched.bottom, covered.left, covered.top,
                covered.right, covered.bottom);
  }
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    if (!is_needed[i]) {
      continue;
    }
    EdramTracker::Draw draw;
    draw.touched = touched;
    draw.aspects = aspects[i];
    draw.written = written[i];
    if (!covered.IsEmpty()) {
      draw.covered = covered;
      draw.overwritten =
          i ? uint8_t((overwritten.color_targets >> (i - 1)) & 1) : overwritten.depth_aspects;
      draw.stencil_value = overwritten.stencil_value;
    }
    if (!i) {
      draw.stencil = GetStencilWrite(register_file(), normalized_depth_control);
    }
    tracker_->PrepareDraw(static_cast<D3D11RenderTarget*>(render_targets[i])->tracked_, draw);
  }
  // Only if there have been any transfers.
  BindRenderTargets();
}

void D3D11RenderTargetCache::BindRenderTargets(ID3D11UnorderedAccessView* pixel_shader_uav) {
  RenderTarget* const* render_targets = last_update_accumulated_render_targets();
  if (!pixel_shader_uav && are_bound_render_targets_valid_ &&
      !std::memcmp(bound_render_targets_, render_targets, sizeof(bound_render_targets_))) {
    return;
  }
  ID3D11RenderTargetView* rtvs[xenos::kMaxColorRenderTargets] = {};
  uint32_t rtv_count = 0;
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    auto* render_target = static_cast<D3D11RenderTarget*>(render_targets[1 + i]);
    if (render_target) {
      rtvs[i] = render_target->rtv_draw();
      rtv_count = i + 1;
    }
  }
  ID3D11DepthStencilView* dsv =
      render_targets[0] ? static_cast<D3D11RenderTarget*>(render_targets[0])->dsv() : nullptr;
  ID3D11DeviceContext* context = command_processor_.GetContext();
  if (pixel_shader_uav) {
    context->OMSetRenderTargetsAndUnorderedAccessViews(xenos::kMaxColorRenderTargets, rtvs, dsv,
                                                       xenos::kMaxColorRenderTargets, 1,
                                                       &pixel_shader_uav, nullptr);
    // Needs to be unbound after the draw.
    are_bound_render_targets_valid_ = false;
    return;
  }
  context->OMSetRenderTargets(rtv_count, rtvs, dsv);
  std::memcpy(bound_render_targets_, render_targets, sizeof(bound_render_targets_));
  are_bound_render_targets_valid_ = true;
}

void D3D11RenderTargetCache::GetBoundRenderTargetSize(uint32_t& width_out,
                                                      uint32_t& height_out) const {
  RenderTarget* const* render_targets = last_update_accumulated_render_targets();
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    if (render_targets[i]) {
      const auto& render_target = *static_cast<const D3D11RenderTarget*>(render_targets[i]);
      width_out = std::min(width_out, render_target.width());
      height_out = std::min(height_out, render_target.height());
    }
  }
}

bool D3D11RenderTargetCache::Resolve(const memory::Memory& memory,
                                     D3D11SharedMemory& shared_memory,
                                     D3D11TextureCache& texture_cache,
                                     uint32_t& written_address_out,
                                     uint32_t& written_length_out) {
  written_address_out = 0;
  written_length_out = 0;

  draw_util::ResolveInfo resolve_info;
  bool fixed_16_truncated_to_minus_1_to_1 = IsFixed16TruncatedToMinus1To1();
  if (!draw_util::GetResolveInfo(register_file(), memory, draw_resolution_scale_x(),
                                 draw_resolution_scale_y(), fixed_16_truncated_to_minus_1_to_1,
                                 fixed_16_truncated_to_minus_1_to_1, resolve_info)) {
    return false;
  }

  // Nothing to copy/clear.
  if (!resolve_info.coordinate_info.width_div_8 || !resolve_info.height_div_8) {
    return true;
  }

  ID3D11DeviceContext* context = command_processor_.GetContext();

  // Copying.
  bool copied = false;
  bool is_repeated = false;
  if (resolve_info.copy_dest_extent_length) {
    draw_util::ResolveCopyShaderConstants copy_shader_constants;
    uint32_t copy_group_count_x, copy_group_count_y;
    draw_util::ResolveCopyShaderIndex copy_shader =
        resolve_info.GetCopyShader(draw_resolution_scale_x(), draw_resolution_scale_y(),
                                   copy_shader_constants, copy_group_count_x, copy_group_count_y);
    assert_true(copy_group_count_x && copy_group_count_y);
    if (copy_shader != draw_util::ResolveCopyShaderIndex::kUnknown) {
      const draw_util::ResolveCopyShaderInfo& copy_shader_info =
          draw_util::resolve_copy_shader_info[size_t(copy_shader)];

      if (contiguous_depth_) {
        // The original shader for 4x multisampling assumes that 8 pixels, so 16 samples, are
        // contiguous, but the 40-sample halves of depth tiles are exchanged. So depth is dumped in
        // the order of color when it's going to be read as depth.
        copy_shader_constants.dest_relative.edram_info.is_depth = 0;
      }

      // Dump the current contents of the render targets owning the affected
      // range to edram_buffer_.
      uint32_t dump_base, dump_row_length_used, dump_rows, dump_pitch;
      resolve_info.GetCopyEdramTileSpan(dump_base, dump_row_length_used, dump_rows, dump_pitch);
      if (tracker_) {
        trace_reason_ = "resolve";
        tracker_->PrepareRead(dump_base, dump_row_length_used, dump_rows, dump_pitch);
      }
      if (IsTracing()) {
        REXGPU_INFO("EDRAM trace: resolve from {}, {} x {} tiles, pitch {}", dump_base,
                    dump_row_length_used, dump_rows, dump_pitch);
      }
      DirectResolve direct;
      const bool is_direct =
          optimizations_.direct && GetDirectResolve(resolve_info, copy_shader, dump_base,
                                                    dump_row_length_used, dump_rows, dump_pitch,
                                                    direct);
      if (IsTracing()) {
        REXGPU_INFO(
            "EDRAM trace: resolve to {:08X} + {:X}, shader {}, format {} to {}, sample select {}, {}",
            resolve_info.copy_dest_extent_start, resolve_info.copy_dest_extent_length,
            copy_shader_info.debug_name,
            uint32_t(copy_shader_constants.dest_relative.edram_info.format),
            uint32_t(resolve_info.copy_dest_info.copy_dest_format),
            uint32_t(resolve_info.copy_dest_coordinate_info.copy_sample_select),
            is_direct ? "direct" : "through the EDRAM buffer");
      }
      // The same from the same contents, and nothing has been written there since then. The
      // textures loaded from there also stay valid. With resolution scaling, there's other memory
      // that's not checked here.
      DoneResolve done_resolve;
      if (optimizations_.repeat && is_direct && !IsDrawResolutionScaled()) {
        done_resolve.constants = copy_shader_constants;
        done_resolve.shader = copy_shader;
        done_resolve.source = direct.source;
        done_resolve.content_serial = direct.source->content_serial_;
        done_resolve.height_div_8 = resolve_info.height_div_8;
        done_resolve.extent_start = resolve_info.copy_dest_extent_start;
        done_resolve.extent_length = resolve_info.copy_dest_extent_length;
        is_repeated = std::any_of(
                          done_resolves_.begin(), done_resolves_.end(),
                          [&](const DoneResolve& other) {
                            return !std::memcmp(&other.constants, &done_resolve.constants,
                                                sizeof(other.constants)) &&
                                   other.shader == done_resolve.shader &&
                                   other.source == done_resolve.source &&
                                   other.content_serial == done_resolve.content_serial &&
                                   other.height_div_8 == done_resolve.height_div_8;
                          }) &&
                      shared_memory.IsWholeRangeGpuWritten(done_resolve.extent_start,
                                                           done_resolve.extent_length);
      }
      if (is_repeated) {
        ++statistics_.resolves_repeated;
      } else if (!is_direct &&
          !DumpRenderTargets(dump_base, dump_row_length_used, dump_rows, dump_pitch,
                             resolve_info.IsCopyingDepth())) {
        REXGPU_ERROR("D3D11RenderTargetCache: Failed to dump host render targets for a resolve");
        return false;
      }

      if (!is_repeated) {
        const uint32_t extent_start = resolve_info.copy_dest_extent_start;
        const uint32_t extent_end = extent_start + resolve_info.copy_dest_extent_length;
        std::erase_if(done_resolves_, [&](const DoneResolve& other) {
          return other.extent_start < extent_end &&
                 other.extent_start + other.extent_length > extent_start;
        });
      }

      // Get the memory to write to - the whole shared memory at 1x1 resolution
      // scale, or a buffer beginning at the destination base when scaled.
      ID3D11UnorderedAccessView* dest_uav = nullptr;
      if (is_repeated) {
        // Not needed.
      } else if (IsDrawResolutionScaled()) {
        dest_uav = texture_cache.GetScaledResolveUAV(
            resolve_info.copy_dest_base,
            resolve_info.copy_dest_extent_start - resolve_info.copy_dest_base +
                resolve_info.copy_dest_extent_length,
            copy_shader_info.dest_bpe_log2);
      } else if (shared_memory.RequestRange(resolve_info.copy_dest_extent_start,
                                            resolve_info.copy_dest_extent_length)) {
        dest_uav = shared_memory.GetUintPow2UAV(copy_shader_info.dest_bpe_log2);
      }
      ID3D11ShaderResourceView* source_srv =
          copy_shader_info.source_is_raw
              ? edram_raw_srv_.Get()
              : edram_uint_srvs_[copy_shader_info.source_bpe_log2 - 2].Get();
      bool constants_uploaded =
          (is_repeated && optimizations_.resolveconstants) || (IsDrawResolutionScaled()
              ? UploadConstants(constants_large_.Get(), &copy_shader_constants.dest_relative,
                                sizeof(copy_shader_constants.dest_relative))
              : UploadConstants(constants_large_.Get(), &copy_shader_constants,
                                sizeof(copy_shader_constants)));
      if (is_direct && !(is_repeated && optimizations_.resolveconstants)) {
        constants_uploaded &= UploadConstants(constants_small_[kDumpCbufferPitches].Get(),
                                              direct.source_offset, 4 * sizeof(uint32_t));
      }
      if (is_repeated) {
        copied = true;
      } else if (dest_uav && constants_uploaded) {
        // The destination may be bound for reading by the previous draw.
        command_processor_.UnbindSharedMemoryFromGraphics();
        ID3D11Buffer* constants[2] = {constants_large_.Get(),
                                      constants_small_[kDumpCbufferPitches].Get()};
        ID3D11ShaderResourceView* srvs[2] = {source_srv};
        const uint32_t binding_count = is_direct ? 2 : 1;
        if (is_direct) {
          srvs[0] = direct.source->srv();
          srvs[1] = direct.source->srv_stencil();
          // The source may be the current render target.
          context->OMSetRenderTargets(0, nullptr, nullptr);
          InvalidateRenderTargetBindings();
          ++statistics_.resolves_direct;
        }
        context->CSSetShader(
            is_direct ? direct.shader : resolve_copy_shaders_[size_t(copy_shader)].Get(), nullptr,
            0);
        context->CSSetConstantBuffers(0, binding_count, constants);
        context->CSSetShaderResources(0, binding_count, srvs);
        context->CSSetUnorderedAccessViews(0, 1, &dest_uav, nullptr);
        command_processor_.CountDispatch();
        context->Dispatch(copy_group_count_x, copy_group_count_y, 1);
        command_processor_.UnbindComputeResources(binding_count, 1, binding_count);
        command_processor_.InvalidateGuestDrawState();
        ++statistics_.resolve_copies;

        // Invalidate textures and mark the range as scaled if needed.
        texture_cache.MarkRangeAsResolved(resolve_info.copy_dest_extent_start,
                                          resolve_info.copy_dest_extent_length);
        shared_memory.OnResolved(resolve_info.copy_dest_extent_start,
                                 resolve_info.copy_dest_extent_length);
        if (done_resolve.source) {
          constexpr size_t kMaxDoneResolveCount = 32;
          if (done_resolves_.size() >= kMaxDoneResolveCount) {
            done_resolves_.erase(done_resolves_.begin());
          }
          done_resolves_.push_back(done_resolve);
        }
        written_address_out = resolve_info.copy_dest_extent_start;
        written_length_out = resolve_info.copy_dest_extent_length;
        copied = true;
      } else {
        REXGPU_ERROR(
            "D3D11RenderTargetCache: Failed to obtain the resolve destination memory region "
            "0x{:08X} (0x{:X} bytes)",
            resolve_info.copy_dest_extent_start, resolve_info.copy_dest_extent_length);
      }
    }
  } else {
    copied = true;
  }

  // Clearing.
  if (tracker_) {
    if (ResolveClearTracked(resolve_info)) {
      ++statistics_.resolve_clears;
    }
  } else if (resolve_info.IsClearingDepth() || resolve_info.IsClearingColor()) {
    Transfer::Rectangle clear_rectangle;
    RenderTarget* clear_render_targets[2];
    // If PrepareHostRenderTargetsResolveClear returns false, may be just an
    // empty region (success) or an error - don't care.
    if (PrepareHostRenderTargetsResolveClear(resolve_info, clear_rectangle, clear_render_targets[0],
                                             clear_transfers_[0], clear_render_targets[1],
                                             clear_transfers_[1])) {
      uint64_t clear_values[2];
      clear_values[0] = resolve_info.rb_depth_clear;
      clear_values[1] =
          resolve_info.rb_color_clear | (uint64_t(resolve_info.rb_color_clear_lo) << 32);
      PerformTransfersAndResolveClears(2, clear_render_targets, clear_transfers_, clear_values,
                                       &clear_rectangle);
      for (RenderTarget* render_target : clear_render_targets) {
        if (render_target) {
          ++static_cast<D3D11RenderTarget*>(render_target)->content_serial_;
        }
      }
      ++statistics_.resolve_clears;
    }
  }

  return copied;
}

bool D3D11RenderTargetCache::ResolveClearTracked(const draw_util::ResolveInfo& resolve_info) {
  if (!resolve_info.IsClearingDepth() && !resolve_info.IsClearingColor()) {
    return false;
  }
  Transfer::Rectangle rectangle;
  RenderTarget* render_targets[2];
  if (!PrepareHostRenderTargetsResolveClear(resolve_info, rectangle, render_targets[0],
                                            clear_transfers_[0], render_targets[1],
                                            clear_transfers_[1])) {
    return false;
  }
  UpdateTrackedOwners();
  if (render_targets[0] && !clear_transfers_[0].empty() &&
      IsHostDepthEncodingDifferent(render_targets[0]->key().GetDepthFormat())) {
    PerformTransfersAndResolveClears(1, render_targets, clear_transfers_, nullptr, &rectangle,
                                     true);
  }
  EdramTracker::Rectangle tracked_rectangle;
  tracked_rectangle.left = rectangle.x_pixels;
  tracked_rectangle.top = rectangle.y_pixels;
  tracked_rectangle.right = rectangle.x_pixels + rectangle.width_pixels;
  tracked_rectangle.bottom = rectangle.y_pixels + rectangle.height_pixels;
  if (tracked_rectangle.IsEmpty()) {
    return true;
  }
  const uint64_t clear_values[2] = {
      resolve_info.rb_depth_clear,
      resolve_info.rb_color_clear | (uint64_t(resolve_info.rb_color_clear_lo) << 32)};
  trace_reason_ = "clear";
  for (uint32_t i = 0; i < 2; ++i) {
    if (!render_targets[i]) {
      continue;
    }
    auto& render_target = *static_cast<D3D11RenderTarget*>(render_targets[i]);
    render_target.last_used_frame_ = frame_;
    ++render_target.content_serial_;
    if (optimizations_.resident) InvalidateResidentPixels(render_target.key(), tracked_rectangle);
    bool is_value_uniform = !render_target.key().Is64bpp() ||
                            uint32_t(clear_values[i]) == uint32_t(clear_values[i] >> 32);
    bool is_deferred = tracker_->Clear(render_target.tracked_, tracked_rectangle,
                                       uint32_t(clear_values[i]), is_value_uniform);
    if (IsTracing()) {
      REXGPU_INFO("EDRAM trace: clear {} {},{} {}x{} to {:08X}{}",
                  render_target.key().GetDebugName(), rectangle.x_pixels, rectangle.y_pixels,
                  rectangle.width_pixels, rectangle.height_pixels, uint32_t(clear_values[i]),
                  is_deferred ? ", deferred" : "");
    }
    if (!is_deferred) {
      D3D11CommandProcessor::GpuPhaseScope gpu_phase(command_processor_,
                                                     GpuTelemetry::kGpuFills);
      BeginRectangleDraws();
      ResolveClear(render_target, clear_values[i], rectangle);
      EndRectangleDraws();
    }
  }
  return true;
}

DXGI_FORMAT D3D11RenderTargetCache::GetColorResourceDXGIFormat(
    xenos::ColorRenderTargetFormat format) const {
  // Typed should be preferred over typeless so there are more opportunities for
  // compression.
  switch (format) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      return gamma_render_target_as_unorm16_ ? DXGI_FORMAT_R16G16B16A16_UNORM
                                             : DXGI_FORMAT_R8G8B8A8_UNORM;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      return DXGI_FORMAT_R10G10B10A2_UNORM;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    // SNORM has two representations of -1.
    case xenos::ColorRenderTargetFormat::k_16_16:
      return DXGI_FORMAT_R16G16_TYPELESS;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    // Floating-point - ensure NaN propagation during ownership transfer for
    // unmodified data.
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      return DXGI_FORMAT_R16G16_TYPELESS;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    // TODO(Triang3l): Check if NaN propagation defined in the D3D11.3
    // specification can be relied on for 32-bit float render targets.
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return DXGI_FORMAT_R32_TYPELESS;
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      return DXGI_FORMAT_R32G32_TYPELESS;
    default:
      assert_unhandled_case(format);
      return DXGI_FORMAT_UNKNOWN;
  }
}

DXGI_FORMAT D3D11RenderTargetCache::GetColorDrawDXGIFormat(
    xenos::ColorRenderTargetFormat format) const {
  switch (format) {
    case xenos::ColorRenderTargetFormat::k_16_16:
      return DXGI_FORMAT_R16G16_SNORM;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      return DXGI_FORMAT_R16G16B16A16_SNORM;
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      return DXGI_FORMAT_R16G16_FLOAT;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return DXGI_FORMAT_R32_FLOAT;
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      return DXGI_FORMAT_R32G32_FLOAT;
    default:
      return GetColorResourceDXGIFormat(format);
  }
}

DXGI_FORMAT D3D11RenderTargetCache::GetColorOwnershipTransferDXGIFormat(
    xenos::ColorRenderTargetFormat format, bool* is_integer_out) const {
  if (is_integer_out) {
    *is_integer_out = true;
  }
  switch (format) {
    case xenos::ColorRenderTargetFormat::k_16_16:
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      return DXGI_FORMAT_R16G16_UINT;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      return DXGI_FORMAT_R16G16B16A16_UINT;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return DXGI_FORMAT_R32_UINT;
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      return DXGI_FORMAT_R32G32_UINT;
    default:
      if (is_integer_out) {
        *is_integer_out = false;
      }
      return GetColorDrawDXGIFormat(format);
  }
}

DXGI_FORMAT D3D11RenderTargetCache::GetDepthResourceDXGIFormat(
    xenos::DepthRenderTargetFormat format) {
  switch (format) {
    case xenos::DepthRenderTargetFormat::kD24S8:
      return DXGI_FORMAT_R24G8_TYPELESS;
    case xenos::DepthRenderTargetFormat::kD24FS8:
      return DXGI_FORMAT_R32G8X24_TYPELESS;
    default:
      assert_unhandled_case(format);
      return DXGI_FORMAT_UNKNOWN;
  }
}

DXGI_FORMAT D3D11RenderTargetCache::GetDepthDSVDXGIFormat(xenos::DepthRenderTargetFormat format) {
  switch (format) {
    case xenos::DepthRenderTargetFormat::kD24S8:
      return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case xenos::DepthRenderTargetFormat::kD24FS8:
      return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    default:
      assert_unhandled_case(format);
      return DXGI_FORMAT_UNKNOWN;
  }
}

DXGI_FORMAT D3D11RenderTargetCache::GetDepthSRVDepthDXGIFormat(
    xenos::DepthRenderTargetFormat format) {
  switch (format) {
    case xenos::DepthRenderTargetFormat::kD24S8:
      return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case xenos::DepthRenderTargetFormat::kD24FS8:
      return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default:
      assert_unhandled_case(format);
      return DXGI_FORMAT_UNKNOWN;
  }
}

DXGI_FORMAT D3D11RenderTargetCache::GetDepthSRVStencilDXGIFormat(
    xenos::DepthRenderTargetFormat format) {
  switch (format) {
    case xenos::DepthRenderTargetFormat::kD24S8:
      return DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    case xenos::DepthRenderTargetFormat::kD24FS8:
      return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
    default:
      assert_unhandled_case(format);
      return DXGI_FORMAT_UNKNOWN;
  }
}

RenderTargetCache::RenderTarget* D3D11RenderTargetCache::CreateRenderTarget(RenderTargetKey key) {
  GpuTelemetry::ScopedNanosecondTimer timer(command_processor_.telemetry(),
                                            GpuTelemetry::kRenderTargetCreationNanoseconds);
  ID3D11Device* device = command_processor_.GetDevice();
  ID3D11DeviceContext* context = command_processor_.GetContext();

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = key.GetWidth() * draw_resolution_scale_x();
  desc.Height =
      GetRenderTargetHeight(key.pitch_tiles_at_32bpp, key.msaa_samples) * draw_resolution_scale_y();
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = key.is_depth ? GetDepthResourceDXGIFormat(key.GetDepthFormat())
                             : GetColorResourceDXGIFormat(key.GetColorFormat());
  if (desc.Format == DXGI_FORMAT_UNKNOWN) {
    REXGPU_ERROR("D3D11RenderTargetCache: Unknown {} render target format {}",
                 key.is_depth ? "depth" : "color", uint32_t(key.resource_format));
    return nullptr;
  }
  if (key.msaa_samples == xenos::MsaaSamples::k2X && !msaa_2x_supported()) {
    desc.SampleDesc.Count = 4;
  } else {
    desc.SampleDesc.Count = UINT(1) << UINT(key.msaa_samples);
  }
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE |
                   (key.is_depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET);
  bool is_multisampled = desc.SampleDesc.Count > 1;

  auto render_target = std::make_unique<D3D11RenderTarget>(key);
  render_target->width_ = desc.Width;
  render_target->height_ = desc.Height;
  HRESULT result = device->CreateTexture2D(&desc, nullptr, &render_target->texture_);
  if (FAILED(result)) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create {} ({}x{}, {} samples): 0x{:08X}",
                 key.GetDebugName(), desc.Width, desc.Height, uint32_t(desc.SampleDesc.Count),
                 uint32_t(result));
    return nullptr;
  }
  ID3D11Texture2D* texture = render_target->texture_.Get();

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  if (is_multisampled) {
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
  } else {
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = 1;
  }
  bool views_created = true;
  // Clear for more determinism, primarily with respect to depth float24 /
  // float32 mirroring.
  if (key.is_depth) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
    dsv_desc.Format = GetDepthDSVDXGIFormat(key.GetDepthFormat());
    dsv_desc.ViewDimension =
        is_multisampled ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
    views_created &=
        SUCCEEDED(device->CreateDepthStencilView(texture, &dsv_desc, &render_target->dsv_));
    srv_desc.Format = GetDepthSRVDepthDXGIFormat(key.GetDepthFormat());
    views_created &=
        SUCCEEDED(device->CreateShaderResourceView(texture, &srv_desc, &render_target->srv_));
    srv_desc.Format = GetDepthSRVStencilDXGIFormat(key.GetDepthFormat());
    views_created &= SUCCEEDED(
        device->CreateShaderResourceView(texture, &srv_desc, &render_target->srv_stencil_));
    if (views_created) {
      context->ClearDepthStencilView(render_target->dsv_.Get(),
                                     D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);
    }
  } else {
    D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
    rtv_desc.Format = GetColorDrawDXGIFormat(key.GetColorFormat());
    rtv_desc.ViewDimension =
        is_multisampled ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
    views_created &=
        SUCCEEDED(device->CreateRenderTargetView(texture, &rtv_desc, &render_target->rtv_draw_));
    DXGI_FORMAT load_format = GetColorOwnershipTransferDXGIFormat(key.GetColorFormat());
    if (rtv_desc.Format != load_format) {
      rtv_desc.Format = load_format;
      views_created &= SUCCEEDED(
          device->CreateRenderTargetView(texture, &rtv_desc, &render_target->rtv_load_separate_));
    }
    srv_desc.Format = load_format;
    views_created &=
        SUCCEEDED(device->CreateShaderResourceView(texture, &srv_desc, &render_target->srv_));
    if (views_created) {
      static const float kZero[4] = {};
      context->ClearRenderTargetView(render_target->rtv_load(), kZero);
    }
  }
  if (!views_created) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the views of {}", key.GetDebugName());
    return nullptr;
  }
  ++statistics_.render_targets_created;
  render_target->bytes_ = uint64_t(desc.Width) * desc.Height * desc.SampleDesc.Count *
                          GetDXGIFormatBytesPerSample(desc.Format);
  statistics_.render_target_bytes += render_target->bytes_;
  render_target->last_used_frame_ = frame_;
  if (tracker_) {
    EdramTracker::TargetInfo info;
    info.base_tiles = key.base_tiles;
    info.pitch_tiles = key.GetPitchTiles();
    info.tile_width_pixels =
        xenos::kEdramTileWidthSamples >> (uint32_t(key.msaa_samples >= xenos::MsaaSamples::k4X) +
                                          uint32_t(key.Is64bpp()));
    info.tile_height_pixels =
        xenos::kEdramTileHeightSamples >> uint32_t(key.msaa_samples >= xenos::MsaaSamples::k2X);
    info.is_depth = key.is_depth;
    info.is_64bpp = key.Is64bpp();
    info.is_depth_eager = key.is_depth && IsHostDepthEncodingDifferent(key.GetDepthFormat());
    render_target->tracked_ = tracker_->AddTarget(info);
    tracked_render_targets_.resize(
        std::max(tracked_render_targets_.size(), size_t(render_target->tracked_) + 1));
    tracked_render_targets_[render_target->tracked_] = render_target.get();
  }
  return render_target.release();
}

bool D3D11RenderTargetCache::IsHostDepthEncodingDifferent(
    xenos::DepthRenderTargetFormat format) const {
  if (format == xenos::DepthRenderTargetFormat::kD24FS8) {
    return !depth_float24_convert_in_pixel_shader_;
  }
  return false;
}

bool D3D11RenderTargetCache::IsGammaFormatHostStorageSeparate() const {
  return gamma_render_target_as_unorm16_;
}

uint32_t D3D11RenderTargetCache::GetTransferShaderBindings(TransferMode mode,
                                                           bool use_stencil_ref) {
  const TransferModeInfo& mode_info = kTransferModes[size_t(mode)];
  return kTransferUsedBindings[size_t(use_stencil_ref ? mode_info.bindings_with_stencil_ref
                                                      : mode_info.bindings_no_stencil_ref)];
}

ID3D11PixelShader* D3D11RenderTargetCache::GetOrCreateTransferShader(TransferShaderKey key) {
  auto it = transfer_shaders_.find(key);
  if (it != transfer_shaders_.end()) {
    return it->second.Get();
  }
  ComPtr<ID3D11PixelShader> shader;
  BuildTransferShader(key);
  std::string error;
  if (!ConvertDxbcToShaderModel5_0(built_shader_.data(), built_shader_.size() * sizeof(uint32_t),
                                   converted_shader_, error)) {
    REXGPU_ERROR(
        "D3D11RenderTargetCache: Failed to convert the ownership transfer shader {:08X}: {}",
        key.key, error);
  } else {
    HRESULT result = command_processor_.GetDevice()->CreatePixelShader(
        converted_shader_.data(), converted_shader_.size() * sizeof(uint32_t), nullptr, &shader);
    if (FAILED(result)) {
      REXGPU_ERROR(
          "D3D11RenderTargetCache: Failed to create the ownership transfer shader {:08X}: "
          "0x{:08X}",
          key.key, uint32_t(result));
    }
  }
  // Even if creation fails, still store the null pointer not to try to create
  // again.
  return transfer_shaders_.emplace(key, std::move(shader)).first->second.Get();
}

ID3D11ComputeShader* D3D11RenderTargetCache::GetOrCreateDumpShader(DumpPipelineKey key) {
  auto it = dump_shaders_.find(key);
  if (it != dump_shaders_.end()) {
    return it->second.Get();
  }
  ComPtr<ID3D11ComputeShader> shader;
  BuildDumpShader(key);
  std::string error;
  if (!ConvertDxbcToShaderModel5_0(built_shader_.data(), built_shader_.size() * sizeof(uint32_t),
                                   converted_shader_, error)) {
    REXGPU_ERROR("D3D11RenderTargetCache: Failed to convert the dumping shader {:08X}: {}", key.key,
                 error);
  } else {
    HRESULT result = command_processor_.GetDevice()->CreateComputeShader(
        converted_shader_.data(), converted_shader_.size() * sizeof(uint32_t), nullptr, &shader);
    if (FAILED(result)) {
      REXGPU_ERROR("D3D11RenderTargetCache: Failed to create the dumping shader {:08X}: 0x{:08X}",
                   key.key, uint32_t(result));
    }
  }
  return dump_shaders_.emplace(key, std::move(shader)).first->second.Get();
}

bool D3D11RenderTargetCache::UploadConstants(ID3D11Buffer* buffer, const void* data, size_t size) {
  CachedConstants* cached = nullptr;
  if (optimizations_.resolveconstants) {
    for (size_t i = 0; i < std::size(constants_small_); ++i) {
      if (buffer == constants_small_[i].Get()) cached = &cached_constants_[i];
    }
    if (buffer == constants_large_.Get()) cached = &cached_constants_.back();
    if (cached && cached->size >= size && !std::memcmp(cached->bytes.data(), data, size)) {
      command_processor_.telemetry().Add(GpuTelemetry::kTransferConstantUploadsSkipped);
      return true;
    }
  }
  ID3D11DeviceContext* context = command_processor_.GetContext();
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    return false;
  }
  std::memcpy(mapped.pData, data, size);
  context->Unmap(buffer, 0);
  if (cached) {
    cached->size = size <= cached->bytes.size() ? size : 0;
    std::memcpy(cached->bytes.data(), data, cached->size);
  }
  return true;
}

void D3D11RenderTargetCache::AppendRectangle(const Transfer::Rectangle& rectangle) {
  // Exact as the viewport size is a power of two.
  constexpr float kPixelsToNdc = 2.0f / kRectangleViewportSize;
  float x0 = -1.0f + float(rectangle.x_pixels * draw_resolution_scale_x()) * kPixelsToNdc;
  float y0 = 1.0f - float(rectangle.y_pixels * draw_resolution_scale_y()) * kPixelsToNdc;
  float x1 = x0 + float(rectangle.width_pixels * draw_resolution_scale_x()) * kPixelsToNdc;
  float y1 = y0 - float(rectangle.height_pixels * draw_resolution_scale_y()) * kPixelsToNdc;
  const float vertices[] = {x0, y0, x1, y0, x0, y1, x0, y1, x1, y0, x1, y1};
  rectangle_vertices_.insert(rectangle_vertices_.end(), std::begin(vertices), std::end(vertices));
}

uint32_t D3D11RenderTargetCache::UploadRectangles(uint32_t& first_vertex_out) {
  constexpr uint32_t kVertexSize = sizeof(float) * 2;
  uint32_t size = uint32_t(rectangle_vertices_.size() * sizeof(float));
  if (!size || size > kRectangleVertexBufferSize) {
    assert_true(size <= kRectangleVertexBufferSize);
    return 0;
  }
  D3D11_MAP map_type = D3D11_MAP_WRITE_NO_OVERWRITE;
  if (kRectangleVertexBufferSize - rectangle_vertex_buffer_position_ < size) {
    rectangle_vertex_buffer_position_ = 0;
    map_type = D3D11_MAP_WRITE_DISCARD;
  }
  ID3D11DeviceContext* context = command_processor_.GetContext();
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context->Map(rectangle_vertex_buffer_.Get(), 0, map_type, 0, &mapped))) {
    return 0;
  }
  std::memcpy(static_cast<uint8_t*>(mapped.pData) + rectangle_vertex_buffer_position_,
              rectangle_vertices_.data(), size);
  context->Unmap(rectangle_vertex_buffer_.Get(), 0);
  first_vertex_out = rectangle_vertex_buffer_position_ / kVertexSize;
  rectangle_vertex_buffer_position_ += size;
  return size / kVertexSize;
}

void D3D11RenderTargetCache::BeginRectangleDraws() {
  ID3D11DeviceContext* context = command_processor_.GetContext();
  command_processor_.InvalidateGuestDrawState();
  constexpr UINT kStride = sizeof(float) * 2;
  constexpr UINT kOffset = 0;
  ID3D11Buffer* vertex_buffer = rectangle_vertex_buffer_.Get();
  context->IASetInputLayout(rectangle_input_layout_.Get());
  context->IASetVertexBuffers(0, 1, &vertex_buffer, &kStride, &kOffset);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(rectangle_vs_.Get(), nullptr, 0);
  context->HSSetShader(nullptr, nullptr, 0);
  context->DSSetShader(nullptr, nullptr, 0);
  context->GSSetShader(nullptr, nullptr, 0);
  context->RSSetState(rasterizer_state_.Get());
  D3D11_VIEWPORT viewport = {};
  viewport.Width = kRectangleViewportSize;
  viewport.Height = kRectangleViewportSize;
  viewport.MaxDepth = 1.0f;
  context->RSSetViewports(1, &viewport);
}

void D3D11RenderTargetCache::EndRectangleDraws() {
  static ID3D11ShaderResourceView* const kNullSrvs[kTransferSRVRegisterCount] = {};
  command_processor_.GetContext()->PSSetShaderResources(0, kTransferSRVRegisterCount, kNullSrvs);
  command_processor_.InvalidateGuestDrawState();
  InvalidateRenderTargetBindings();
}

void D3D11RenderTargetCache::StoreHostDepth(D3D11RenderTarget& render_target,
                                            const std::vector<Transfer>& transfers,
                                            const Transfer::Rectangle* resolve_clear_rectangle) {
  ID3D11DeviceContext* context = command_processor_.GetContext();
  RenderTargetKey key = render_target.key();
  bool is_set_up = false;
  HostDepthStoreConstants constants;
  constants.render_target =
      GetHostDepthStoreRenderTargetConstant(key.pitch_tiles_at_32bpp, msaa_2x_supported_);
  for (const Transfer& transfer : transfers) {
    if (transfer.host_depth_source != &render_target) {
      continue;
    }
    if (!is_set_up) {
      is_set_up = true;
      // This buffer is used for resolves too.
      dumped_tiles_ = {};
      resident_edram_.Reset();
      // A texture bound for output can't be read.
      context->OMSetRenderTargets(0, nullptr, nullptr);
      InvalidateRenderTargetBindings();
      ID3D11Buffer* constant_buffer = constants_small_[0].Get();
      ID3D11ShaderResourceView* srv = render_target.srv();
      ID3D11UnorderedAccessView* uav = edram_uint_uavs_[2].Get();
      context->CSSetShader(host_depth_store_shaders_[size_t(key.msaa_samples)].Get(), nullptr, 0);
      context->CSSetConstantBuffers(0, 1, &constant_buffer);
      context->CSSetShaderResources(0, 1, &srv);
      context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    }
    Transfer::Rectangle rectangles[Transfer::kMaxRectanglesWithCutout];
    uint32_t rectangle_count =
        transfer.GetRectangles(key.base_tiles, key.pitch_tiles_at_32bpp, key.msaa_samples, false,
                               rectangles, resolve_clear_rectangle);
    for (uint32_t i = 0; i < rectangle_count; ++i) {
      uint32_t group_count_x, group_count_y;
      GetHostDepthStoreRectangleInfo(rectangles[i], key.msaa_samples, constants.rectangle,
                                     group_count_x, group_count_y);
      if (!UploadConstants(constants_small_[0].Get(), &constants, sizeof(constants))) {
        continue;
      }
      command_processor_.CountDispatch();
      context->Dispatch(group_count_x, group_count_y, 1);
    }
  }
  if (is_set_up) {
    command_processor_.UnbindComputeResources(1, 1, 1);
  }
}

void D3D11RenderTargetCache::PerformTransfersAndResolveClears(
    uint32_t render_target_count, RenderTarget* const* render_targets,
    const std::vector<Transfer>* render_target_transfers,
    const uint64_t* render_target_resolve_clear_values,
    const Transfer::Rectangle* resolve_clear_rectangle, bool depth_only) {
  bool resolve_clear_needed = render_target_resolve_clear_values && resolve_clear_rectangle;
  bool any_transfers = false;
  for (uint32_t i = 0; i < render_target_count; ++i) {
    any_transfers |= render_targets[i] && !render_target_transfers[i].empty();
  }
  if (!any_transfers && !resolve_clear_needed) {
    return;
  }
  GpuTelemetry::ScopedNanosecondTimer timer(command_processor_.telemetry(),
                                            GpuTelemetry::kTransferNanoseconds);
  D3D11CommandProcessor::GpuPhaseScope gpu_phase(command_processor_, GpuTelemetry::kGpuTransfers);

  ID3D11DeviceContext* context = command_processor_.GetContext();

  // Do host depth storing for the depth destination (assuming there can be only
  // one depth destination) where depth destination == host depth source.
  for (uint32_t i = 0; i < render_target_count; ++i) {
    if (render_targets[i] && render_targets[i]->key().is_depth) {
      StoreHostDepth(*static_cast<D3D11RenderTarget*>(render_targets[i]),
                     render_target_transfers[i], resolve_clear_rectangle);
      break;
    }
  }

  BeginRectangleDraws();

  for (uint32_t i = 0; i < render_target_count; ++i) {
    if (!render_targets[i]) {
      continue;
    }
    auto& dest = *static_cast<D3D11RenderTarget*>(render_targets[i]);
    RenderTargetKey dest_key = dest.key();
    const std::vector<Transfer>& transfers = render_target_transfers[i];

    if (!transfers.empty()) {
      uint32_t dest_pitch_tiles = dest_key.GetPitchTiles();
      bool dest_is_64bpp = dest_key.Is64bpp();

      BindTransferDestination(dest);
      ++dest.content_serial_;
      if (optimizations_.resident) {
        if (dest_key.Is64bpp()) {
          resident_edram_.Reset();
        } else {
          for (const Transfer& transfer : transfers) {
            resident_edram_.Invalidate(transfer.start_tiles, transfer.end_tiles - transfer.start_tiles);
          }
        }
      }

      // Gather the invocations and sort them to reduce state and binding
      // switches.
      bool need_stencil_bit_draws =
          dest_key.is_depth && !use_stencil_reference_output_ && !depth_only;
      current_transfer_invocations_.clear();
      current_transfer_invocations_.reserve(transfers.size() << uint32_t(need_stencil_bit_draws));
      uint32_t sort_index = 0;
      TransferShaderKey shader_key;
      shader_key.dest_msaa_samples = dest_key.msaa_samples;
      shader_key.dest_resource_format = dest_key.resource_format;
      rectangle_vertices_.clear();
      for (uint32_t j = 0; j <= uint32_t(need_stencil_bit_draws); ++j) {
        // j == 0 - color or depth.
        // j == 1 - stencil bits, which never have a host depth source.
        for (const Transfer& transfer : transfers) {
          assert_not_null(transfer.source);
          static_cast<D3D11RenderTarget*>(transfer.source)->SetTemporarySortIndex(UINT32_MAX);
          if (transfer.host_depth_source) {
            static_cast<D3D11RenderTarget*>(transfer.host_depth_source)
                ->SetTemporarySortIndex(UINT32_MAX);
          }
        }
        for (const Transfer& transfer : transfers) {
          ++statistics_.transfers;
          if (!j) {
            statistics_.transferred_tiles += transfer.end_tiles - transfer.start_tiles;
          }
          auto& source = *static_cast<D3D11RenderTarget*>(transfer.source);
          auto* host_depth_source =
              j ? nullptr : static_cast<D3D11RenderTarget*>(transfer.host_depth_source);
          if (host_depth_source && host_depth_source->temporary_sort_index() == UINT32_MAX) {
            host_depth_source->SetTemporarySortIndex(sort_index++);
          }
          if (source.temporary_sort_index() == UINT32_MAX) {
            source.SetTemporarySortIndex(sort_index++);
          }
          RenderTargetKey source_key = source.key();
          shader_key.source_msaa_samples = source_key.msaa_samples;
          shader_key.source_resource_format = source_key.resource_format;
          bool host_depth_source_is_copy = host_depth_source == &dest;
          shader_key.host_depth_source_is_copy = host_depth_source_is_copy;
          // The host depth copy buffer has only raw samples.
          shader_key.host_depth_source_msaa_samples =
              (host_depth_source && !host_depth_source_is_copy)
                  ? host_depth_source->key().msaa_samples
                  : xenos::MsaaSamples::k1X;
          if (j) {
            shader_key.mode = source_key.is_depth ? TransferMode::kDepthToStencilBit
                                                  : TransferMode::kColorToStencilBit;
            // Gather the rectangles to clear the stencil in.
            Transfer::Rectangle rectangles[Transfer::kMaxRectanglesWithCutout];
            uint32_t rectangle_count = transfer.GetRectangles(
                dest_key.base_tiles, dest_pitch_tiles, dest_key.msaa_samples, dest_is_64bpp,
                rectangles, resolve_clear_rectangle);
            for (uint32_t k = 0; k < rectangle_count; ++k) {
              AppendRectangle(rectangles[k]);
            }
          } else if (dest_key.is_depth) {
            if (host_depth_source) {
              shader_key.mode = source_key.is_depth ? TransferMode::kDepthAndHostDepthToDepth
                                                    : TransferMode::kColorAndHostDepthToDepth;
            } else {
              shader_key.mode =
                  source_key.is_depth ? TransferMode::kDepthToDepth : TransferMode::kColorToDepth;
            }
          } else {
            shader_key.mode =
                source_key.is_depth ? TransferMode::kDepthToColor : TransferMode::kColorToColor;
          }
          current_transfer_invocations_.emplace_back(transfer, shader_key);
          if (j) {
            current_transfer_invocations_.back().transfer.host_depth_source = nullptr;
          } else if (depth_only) {
            current_transfer_invocations_.back().stencil_bits = 0;
          }
        }
      }

      // Clear the stencil to 0 where it will be loaded - will be setting the
      // bits that need to be 1 by discarding samples.
      uint32_t first_vertex;
      if (need_stencil_bit_draws) {
        uint32_t vertex_count = UploadRectangles(first_vertex);
        if (vertex_count) {
          context->PSSetShader(nullptr, nullptr, 0);
          context->OMSetDepthStencilState(stencil_clear_state_.Get(), 0);
          context->Draw(vertex_count, first_vertex);
          ++statistics_.transfer_draws;
        }
      }

      DrawTransferInvocations(dest, resolve_clear_rectangle);
    }

    if (resolve_clear_needed) {
      ResolveClear(dest, render_target_resolve_clear_values[i], *resolve_clear_rectangle);
    }
  }

  EndRectangleDraws();
}

void D3D11RenderTargetCache::BindTransferDestination(D3D11RenderTarget& dest) {
  ID3D11DeviceContext* context = command_processor_.GetContext();
  RenderTargetKey dest_key = dest.key();
  // Bind the destination first, so previous outputs become usable as
  // sources, and the destination, if it was a source for the previous render
  // target, must not be bound as one.
  static ID3D11ShaderResourceView* const kNullSrvs[kTransferSRVRegisterCount] = {};
  context->PSSetShaderResources(0, kTransferSRVRegisterCount, kNullSrvs);
  if (dest_key.is_depth) {
    context->OMSetRenderTargets(0, nullptr, dest.dsv());
  } else {
    ID3D11RenderTargetView* rtv = dest.rtv_load();
    context->OMSetRenderTargets(1, &rtv, nullptr);
  }
  // When 2x is emulated with 4x, using sample 0 as 0 and 3 as 1.
  UINT sample_mask =
      dest_key.msaa_samples == xenos::MsaaSamples::k2X && !msaa_2x_supported_ ? 0b1001
                                                                              : UINT_MAX;
  context->OMSetBlendState(nullptr, nullptr, sample_mask);
  ID3D11Buffer* pixel_constant_buffers[3];
  for (uint32_t i = 0; i < 3; ++i) {
    pixel_constant_buffers[i] = constants_small_[i].Get();
  }
  context->PSSetConstantBuffers(0, 3, pixel_constant_buffers);
}

void D3D11RenderTargetCache::DrawTransferInvocations(
    D3D11RenderTarget& dest, const Transfer::Rectangle* resolve_clear_rectangle) {
  ID3D11DeviceContext* context = command_processor_.GetContext();
  RenderTargetKey dest_key = dest.key();
  uint32_t dest_pitch_tiles = dest_key.GetPitchTiles();
  bool dest_is_64bpp = dest_key.Is64bpp();
  std::sort(current_transfer_invocations_.begin(), current_transfer_invocations_.end());
  // State is local to this destination batch. Between batches the guest,
  // clears, other transfers or compute work may overwrite these bindings.
  const bool cache_bindings = optimizations_.transfercache && !stencil_scan_vs_;
  bool srvs_valid = false;
  ID3D11ShaderResourceView* previous_srvs[kTransferSRVRegisterCount] = {};
  ID3D11PixelShader* previous_shader = nullptr;
  std::optional<TransferAddressConstant> previous_address, previous_host_depth_address;
  auto upload_address = [&](uint32_t slot, const TransferAddressConstant& value,
                            std::optional<TransferAddressConstant>& previous) {
    if (cache_bindings && previous && *previous == value) {
      command_processor_.telemetry().Add(GpuTelemetry::kTransferConstantUploadsSkipped);
      return true;
    }
    if (!UploadConstants(constants_small_[slot].Get(), &value, sizeof(value))) {
      previous.reset();
      return false;
    }
    if (cache_bindings) previous = value;
    return true;
  };
  uint32_t first_vertex;
  for (auto it = current_transfer_invocations_.cbegin();
       it != current_transfer_invocations_.cend(); ++it) {
    // Merge transfers from the same source into one draw.
    auto it_first = it, it_last = it;
    for (auto it_merge = std::next(it);
         it_merge != current_transfer_invocations_.cend() &&
         it_first->CanBeMergedIntoOneDraw(*it_merge);
         ++it_merge) {
      it_last = it_merge;
    }
    rectangle_vertices_.clear();
    for (auto it_merged = it_first; it_merged <= it_last; ++it_merged) {
      Transfer::Rectangle rectangles[Transfer::kMaxRectanglesWithCutout];
      uint32_t rectangle_count = it_merged->transfer.GetRectangles(
          dest_key.base_tiles, dest_pitch_tiles, dest_key.msaa_samples, dest_is_64bpp,
          rectangles, resolve_clear_rectangle);
      for (uint32_t j = 0; j < rectangle_count; ++j) {
        AppendRectangle(rectangles[j]);
      }
    }
    // Skip the merged transfers in the subsequent iterations.
    it = it_last;

    ID3D11PixelShader* shader = GetOrCreateTransferShader(it->shader_key);
    if (!shader) {
      continue;
    }
    uint32_t vertex_count = UploadRectangles(first_vertex);
    if (!vertex_count) {
      continue;
    }

    auto& source = *static_cast<D3D11RenderTarget*>(it->transfer.source);
    auto* host_depth_source = static_cast<D3D11RenderTarget*>(it->transfer.host_depth_source);
    uint32_t bindings =
        GetTransferShaderBindings(it->shader_key.mode, use_stencil_reference_output_);
    ID3D11ShaderResourceView* srvs[kTransferSRVRegisterCount] = {};
    if (bindings & kTransferBindingColorSRVBit) {
      srvs[kTransferSRVRegisterColor] = source.srv();
    }
    if (bindings & kTransferBindingDepthSRVBit) {
      srvs[kTransferSRVRegisterDepth] = source.srv();
    }
    if (bindings & kTransferBindingStencilSRVBit) {
      srvs[kTransferSRVRegisterStencil] = source.srv_stencil();
    }
    if (bindings & kTransferBindingHostDepthSRVBit) {
      assert_not_null(host_depth_source);
      srvs[kTransferSRVRegisterHostDepth] = it->shader_key.host_depth_source_is_copy
                                                ? edram_uint_srvs_[0].Get()
                                                : host_depth_source->srv();
    }
    if (!cache_bindings || !srvs_valid || std::memcmp(previous_srvs, srvs, sizeof(srvs))) {
      context->PSSetShaderResources(0, kTransferSRVRegisterCount, srvs);
      if (cache_bindings) {
        std::memcpy(previous_srvs, srvs, sizeof(srvs));
        srvs_valid = true;
      }
    } else {
      command_processor_.telemetry().Add(GpuTelemetry::kTransferResourceBindsSkipped);
    }

    TransferAddressConstant address_constant;
    address_constant.dest_pitch = dest_pitch_tiles;
    address_constant.source_pitch = source.key().GetPitchTiles();
    address_constant.source_to_dest =
        int32_t(dest_key.base_tiles) - int32_t(source.key().base_tiles);
    if (!upload_address(kTransferCBVRegisterAddress, address_constant, previous_address)) {
      continue;
    }
    if (bindings & kTransferBindingHostDepthAddressConstantBit) {
      TransferAddressConstant host_depth_address_constant;
      host_depth_address_constant.dest_pitch = dest_pitch_tiles;
      host_depth_address_constant.source_pitch = host_depth_source->key().GetPitchTiles();
      host_depth_address_constant.source_to_dest =
          int32_t(dest_key.base_tiles) - int32_t(host_depth_source->key().base_tiles);
      if (!upload_address(kTransferCBVRegisterHostDepthAddress, host_depth_address_constant,
                          previous_host_depth_address)) {
        continue;
      }
    }

    bool is_stencil_bit = (bindings & kTransferBindingStencilMaskConstantBit) != 0;
    D3D11CommandProcessor::GpuPhaseScope gpu_phase(
        command_processor_, is_stencil_bit      ? GpuTelemetry::kGpuStencilTransfers
                            : dest_key.is_depth ? GpuTelemetry::kGpuDepthTransfers
                                                : GpuTelemetry::kGpuColorTransfers);
    // Few of the bits are usually used, but each needs a pass of the whole area. So first
    // find out which are.
    ID3D11PixelShader* scan_shader = nullptr;
    if (is_stencil_bit && stencil_scan_vs_) {
      TransferShaderKey scan_shader_key = it->shader_key;
      scan_shader_key.stencil_scan = 1;
      scan_shader = GetOrCreateTransferShader(scan_shader_key);
    }
    if (scan_shader) {
      static const UINT kZero[4] = {};
      ID3D11UnorderedAccessView* scan_uav = stencil_scan_uav_.Get();
      context->ClearUnorderedAccessViewUint(scan_uav, kZero);
      // With the destination still bound for its sample count.
      context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, dest.dsv(), 0, 1,
                                                         &scan_uav, nullptr);
      context->OMSetDepthStencilState(depth_disabled_state_.Get(), 0);
      context->PSSetShader(scan_shader, nullptr, 0);
      context->Draw(vertex_count, first_vertex);
      ++statistics_.transfer_draws;
      context->OMSetRenderTargets(0, nullptr, dest.dsv());
      ID3D11ShaderResourceView* scan_srv = stencil_scan_srv_.Get();
      context->VSSetShaderResources(0, 1, &scan_srv);
      context->VSSetShader(stencil_scan_vs_.Get(), nullptr, 0);
    }

    if (!cache_bindings || previous_shader != shader) {
      context->PSSetShader(shader, nullptr, 0);
      previous_shader = shader;
    } else {
      command_processor_.telemetry().Add(GpuTelemetry::kTransferShaderBindsSkipped);
    }
    if (is_stencil_bit) {
      statistics_.stencil_passes += std::popcount(it->stencil_bits);
      statistics_.stencil_passes_avoided += 8 - std::popcount(it->stencil_bits);
      for (uint32_t j = 0; j < 8; ++j) {
        if (!(it->stencil_bits & (1 << j))) {
          continue;
        }
        ID3D11Buffer* stencil_bit_constants = stencil_bit_constants_[j].Get();
        context->PSSetConstantBuffers(kTransferCBVRegisterStencilMask, 1,
                                      &stencil_bit_constants);
        if (scan_shader) {
          context->VSSetConstantBuffers(0, 1, &stencil_bit_constants);
        }
        context->OMSetDepthStencilState(stencil_bit_states_[j].Get(), UINT8_MAX);
        ID3D11Query* pass_query = command_processor_.BeginStencilPassQuery();
        context->Draw(vertex_count, first_vertex);
        if (pass_query) {
          context->End(pass_query);
        }
        ++statistics_.transfer_draws;
      }
      if (scan_shader) {
        ID3D11ShaderResourceView* null_srv = nullptr;
        context->VSSetShaderResources(0, 1, &null_srv);
        context->VSSetShader(rectangle_vs_.Get(), nullptr, 0);
      }
    } else {
      ID3D11DepthStencilState* state = depth_disabled_state_.Get();
      if (dest_key.is_depth) {
        ++statistics_.depth_transfer_draws;
        if (it->is_stencil_only) {
          state = stencil_clear_state_.Get();
        } else {
          state = it->stencil_bits ? depth_transfer_state_.Get() : depth_only_transfer_state_.Get();
        }
      }
      context->OMSetDepthStencilState(state, 0);
      context->Draw(vertex_count, first_vertex);
      ++statistics_.transfer_draws;
    }
  }
}

template <typename F>
void D3D11RenderTargetCache::ForEachRunPart(RenderTargetKey key, const EdramTracker::Run& run,
                                            F&& function) {
  // Transfers are either before the EDRAM addressing wrapping or after it.
  uint32_t base = key.base_tiles;
  if (run.start_tiles < base && run.end_tiles > base) {
    function(run.start_tiles, base);
    function(base, run.end_tiles);
  } else {
    function(run.start_tiles, run.end_tiles);
  }
}

void D3D11RenderTargetCache::CopyTiles(EdramTracker::Target dest_target,
                                       const std::vector<EdramTracker::Run>& runs) {
  GpuTelemetry::ScopedNanosecondTimer timer(command_processor_.telemetry(),
                                            GpuTelemetry::kTransferNanoseconds);
  D3D11CommandProcessor::GpuPhaseScope gpu_phase(command_processor_, GpuTelemetry::kGpuTransfers);
  ID3D11DeviceContext* context = command_processor_.GetContext();
  D3D11RenderTarget& dest = *tracked_render_targets_[dest_target];
  RenderTargetKey dest_key = dest.key();
  uint32_t dest_pitch_tiles = dest_key.GetPitchTiles();
  bool dest_is_64bpp = dest_key.Is64bpp();
  if (optimizations_.resident) {
    if (dest_is_64bpp) {
      resident_edram_.Reset();
    } else {
      for (const auto& run : runs) {
        resident_edram_.Invalidate(run.start_tiles, run.end_tiles - run.start_tiles);
      }
    }
  }

  BeginRectangleDraws();
  BindTransferDestination(dest);

  for (const EdramTracker::Run& run : runs) {
    tracked_render_targets_[run.source]->SetTemporarySortIndex(UINT32_MAX);
  }
  current_transfer_invocations_.clear();
  uint32_t sort_index = 0;
  // The values of the known bits of the areas where stencil is transferred bit by bit.
  uint32_t stencil_values_used[8] = {};
  for (const EdramTracker::Run& run : runs) {
    D3D11RenderTarget& source = *tracked_render_targets_[run.source];
    if (source.temporary_sort_index() == UINT32_MAX) {
      source.SetTemporarySortIndex(sort_index++);
    }
    RenderTargetKey source_key = source.key();
    uint32_t tile_count = run.end_tiles - run.start_tiles;
    ++statistics_.transfers;
    statistics_.transferred_tiles += tile_count;
    if (IsTracing()) {
      REXGPU_INFO("EDRAM trace: copy {}...{} {} <- {},{}{} known stencil {:02X}, for {}",
                  run.start_tiles, run.end_tiles, dest_key.GetDebugName(),
                  source_key.GetDebugName(),
                  (run.aspects & EdramTracker::kMain) ? (dest_key.is_depth ? " depth" : " color")
                                                      : "",
                  (run.aspects & EdramTracker::kStencil) ? " stencil" : "",
                  run.stencil_known_bits, trace_reason_);
    }
    TransferShaderKey shader_key;
    shader_key.dest_msaa_samples = dest_key.msaa_samples;
    shader_key.dest_resource_format = dest_key.resource_format;
    shader_key.source_msaa_samples = source_key.msaa_samples;
    shader_key.source_resource_format = source_key.resource_format;
    shader_key.host_depth_source_msaa_samples = xenos::MsaaSamples::k1X;
    bool stencil_bit_by_bit =
        (run.aspects & EdramTracker::kStencil) && !use_stencil_reference_output_;
    if (stencil_bit_by_bit) {
      stencil_values_used[run.value >> 5] |= UINT32_C(1) << (run.value & 31);
    }
    ForEachRunPart(dest_key, run, [&](uint32_t start_tiles, uint32_t end_tiles) {
      Transfer transfer(start_tiles, end_tiles, &source, nullptr);
      if ((run.aspects & EdramTracker::kMain) || !stencil_bit_by_bit) {
        if (dest_key.is_depth) {
          shader_key.mode =
              source_key.is_depth ? TransferMode::kDepthToDepth : TransferMode::kColorToDepth;
        } else {
          shader_key.mode =
              source_key.is_depth ? TransferMode::kDepthToColor : TransferMode::kColorToColor;
        }
        TransferInvocation& invocation =
            current_transfer_invocations_.emplace_back(transfer, shader_key);
        if (dest_key.is_depth) {
          invocation.stencil_bits =
              (run.aspects & EdramTracker::kStencil) && !stencil_bit_by_bit ? UINT8_MAX : 0;
          invocation.is_stencil_only = !(run.aspects & EdramTracker::kMain);
        }
      }
      if (stencil_bit_by_bit) {
        if (run.stencil_known_bits != UINT8_MAX) {
          shader_key.mode = source_key.is_depth ? TransferMode::kDepthToStencilBit
                                                : TransferMode::kColorToStencilBit;
          current_transfer_invocations_.emplace_back(transfer, shader_key).stencil_bits =
              uint8_t(~run.stencil_known_bits);
        } else {
          statistics_.stencil_passes_avoided += 8;
        }
      }
    });
  }

  // Write the known bits of the stencil, and zero to those to be set where needed.
  for (uint32_t value = 0; value < 256; ++value) {
    if (!(stencil_values_used[value >> 5] & (UINT32_C(1) << (value & 31)))) {
      continue;
    }
    D3D11CommandProcessor::GpuPhaseScope stencil_phase(command_processor_,
                                                       GpuTelemetry::kGpuStencilTransfers);
    rectangle_vertices_.clear();
    for (const EdramTracker::Run& run : runs) {
      if (!(run.aspects & EdramTracker::kStencil) || run.value != value) {
        continue;
      }
      ForEachRunPart(dest_key, run, [&](uint32_t start_tiles, uint32_t end_tiles) {
        Transfer::Rectangle rectangles[Transfer::kMaxRectanglesWithoutCutout];
        uint32_t rectangle_count = Transfer::GetRangeRectangles(
            start_tiles, end_tiles, dest_key.base_tiles, dest_pitch_tiles, dest_key.msaa_samples,
            dest_is_64bpp, rectangles);
        for (uint32_t i = 0; i < rectangle_count; ++i) {
          AppendRectangle(rectangles[i]);
        }
      });
    }
    uint32_t first_vertex;
    uint32_t vertex_count = UploadRectangles(first_vertex);
    if (vertex_count) {
      context->PSSetShader(nullptr, nullptr, 0);
      context->OMSetDepthStencilState(stencil_clear_state_.Get(), value);
      context->Draw(vertex_count, first_vertex);
      ++statistics_.transfer_draws;
    }
  }

  DrawTransferInvocations(dest, nullptr);
  EndRectangleDraws();
}

void D3D11RenderTargetCache::FillTiles(EdramTracker::Target dest_target,
                                       const std::vector<EdramTracker::Run>& runs) {
  GpuTelemetry::ScopedNanosecondTimer timer(command_processor_.telemetry(),
                                            GpuTelemetry::kTransferNanoseconds);
  D3D11CommandProcessor::GpuPhaseScope gpu_phase(command_processor_, GpuTelemetry::kGpuTransfers);
  D3D11CommandProcessor::GpuPhaseScope fill_phase(command_processor_, GpuTelemetry::kGpuFills);
  D3D11RenderTarget& dest = *tracked_render_targets_[dest_target];
  RenderTargetKey dest_key = dest.key();
  auto get_clear_value = [&](uint32_t value) {
    return value | (dest_key.Is64bpp() ? uint64_t(value) << 32 : 0);
  };
  bool is_whole = tracker_->CanFillWhole(dest_target, runs);
  if (optimizations_.resident) {
    if (is_whole || dest_key.Is64bpp()) {
      resident_edram_.Reset();
    } else {
      for (const auto& run : runs) {
        resident_edram_.Invalidate(run.start_tiles, run.end_tiles - run.start_tiles);
      }
    }
  }
  if (IsTracing()) {
    for (const EdramTracker::Run& run : runs) {
      REXGPU_INFO("EDRAM trace: fill {}...{} {} aspects {} with {:08X}{}, for {}", run.start_tiles,
                  run.end_tiles, dest_key.GetDebugName(), run.aspects, run.value,
                  is_whole ? " (whole)" : "", trace_reason_);
    }
  }
  BeginRectangleDraws();
  // The same value in different places is common, different values are not.
  std::vector<bool> are_done(runs.size());
  for (size_t i = 0; i < runs.size(); ++i) {
    if (are_done[i]) {
      continue;
    }
    rectangle_vertices_.clear();
    for (size_t j = i; j < runs.size(); ++j) {
      if (runs[j].aspects != runs[i].aspects || runs[j].value != runs[i].value) {
        continue;
      }
      are_done[j] = true;
      ForEachRunPart(dest_key, runs[j], [&](uint32_t start_tiles, uint32_t end_tiles) {
        Transfer::Rectangle rectangles[Transfer::kMaxRectanglesWithoutCutout];
        uint32_t rectangle_count = Transfer::GetRangeRectangles(
            start_tiles, end_tiles, dest_key.base_tiles, dest_key.GetPitchTiles(),
            dest_key.msaa_samples, dest_key.Is64bpp(), rectangles);
        for (uint32_t k = 0; k < rectangle_count; ++k) {
          AppendRectangle(rectangles[k]);
        }
      });
    }
    Fill(dest, get_clear_value(runs[i].value), runs[i].aspects, is_whole);
  }
  EndRectangleDraws();
}

void D3D11RenderTargetCache::ResolveClear(D3D11RenderTarget& render_target, uint64_t clear_value,
                                          const Transfer::Rectangle& rectangle) {
  RenderTargetKey key = render_target.key();
  // The rectangle is already clamped by PrepareHostRenderTargetsResolveClear.
  if (!rectangle.width_pixels || !rectangle.height_pixels) {
    return;
  }
  bool is_full = !rectangle.x_pixels && !rectangle.y_pixels &&
                 rectangle.width_pixels * draw_resolution_scale_x() >= render_target.width() &&
                 rectangle.height_pixels * draw_resolution_scale_y() >= render_target.height();
  if (optimizations_.resident) {
    if (is_full) resident_edram_.Reset();
    else InvalidateResidentPixels(key, {rectangle.x_pixels, rectangle.y_pixels,
        rectangle.x_pixels + rectangle.width_pixels, rectangle.y_pixels + rectangle.height_pixels});
  }
  rectangle_vertices_.clear();
  AppendRectangle(rectangle);
  Fill(render_target, clear_value, EdramTracker::kMain | EdramTracker::kStencil, is_full);
}

void D3D11RenderTargetCache::Fill(D3D11RenderTarget& render_target, uint64_t clear_value,
                                  uint8_t aspects, bool is_full) {
  ID3D11DeviceContext* context = command_processor_.GetContext();
  RenderTargetKey key = render_target.key();
  if (key.is_depth) {
    uint32_t depth_guest_clear_value = (uint32_t(clear_value) >> 8) & 0xFFFFFF;
    float depth_host_clear_value = 0.0f;
    switch (key.GetDepthFormat()) {
      case xenos::DepthRenderTargetFormat::kD24S8:
        depth_host_clear_value = xenos::UNorm24To32(depth_guest_clear_value);
        break;
      case xenos::DepthRenderTargetFormat::kD24FS8:
        // Taking [0, 2) -> [0, 1) remapping into account.
        depth_host_clear_value = xenos::Float20e4To32(depth_guest_clear_value) * 0.5f;
        break;
    }
    UINT stencil_clear_value = UINT(clear_value) & 0xFF;
    if (is_full) {
      context->ClearDepthStencilView(
          render_target.dsv(),
          ((aspects & EdramTracker::kMain) ? D3D11_CLEAR_DEPTH : 0) |
              ((aspects & EdramTracker::kStencil) ? D3D11_CLEAR_STENCIL : 0),
          depth_host_clear_value, UINT8(stencil_clear_value));
      ++statistics_.fill_whole_clears;
      return;
    }
    // No clears of depth / stencil rectangles in Direct3D 11. Setting the depth
    // via an empty viewport depth range.
    uint32_t first_vertex;
    uint32_t vertex_count = UploadRectangles(first_vertex);
    if (!vertex_count) {
      return;
    }
    D3D11_VIEWPORT viewport = {};
    viewport.Width = kRectangleViewportSize;
    viewport.Height = kRectangleViewportSize;
    viewport.MinDepth = depth_host_clear_value;
    viewport.MaxDepth = depth_host_clear_value;
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(0, nullptr, render_target.dsv());
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    ID3D11DepthStencilState* state = depth_stencil_clear_state_.Get();
    if (aspects == EdramTracker::kMain) {
      state = depth_only_fill_state_.Get();
    } else if (aspects == EdramTracker::kStencil) {
      state = stencil_clear_state_.Get();
    }
    context->OMSetDepthStencilState(state, stencil_clear_value);
    context->PSSetShader(nullptr, nullptr, 0);
    context->Draw(vertex_count, first_vertex);
    ++statistics_.transfer_draws;
    ++statistics_.fill_draws;
    // Restore the viewport for transfers.
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    context->RSSetViewports(1, &viewport);
    return;
  }

  float color_float[4] = {};
  uint32_t color_uint[4] = {};
  bool is_uint = false;
  GetColorOwnershipTransferDXGIFormat(key.GetColorFormat(), &is_uint);
  switch (key.GetColorFormat()) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      for (uint32_t i = 0; i < 4; ++i) {
        color_float[i] = ((clear_value >> (i * 8)) & 0xFF) * (1.0f / 0xFF);
      }
      if (key.GetColorFormat() == xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA) {
        // Represented by linear stored in R16G16B16A16_UNORM.
        for (uint32_t i = 0; i < 3; ++i) {
          color_float[i] = xenos::PWLGammaToLinear(color_float[i]);
        }
      }
      break;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      for (uint32_t i = 0; i < 3; ++i) {
        color_float[i] = ((clear_value >> (i * 10)) & 0x3FF) * (1.0f / 0x3FF);
      }
      color_float[3] = ((clear_value >> 30) & 0x3) * (1.0f / 0x3);
      break;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      for (uint32_t i = 0; i < 3; ++i) {
        color_float[i] = xenos::Float7e3To32((clear_value >> (i * 10)) & 0x3FF);
      }
      color_float[3] = ((clear_value >> 30) & 0x3) * (1.0f / 0x3);
      break;
    case xenos::ColorRenderTargetFormat::k_16_16:
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      // Using uint for loading both. Disregarding the current -32...32 vs.
      // -1...1 settings for consistency with color clear via depth aliasing.
      for (uint32_t i = 0; i < 4; ++i) {
        color_uint[i] = uint32_t((clear_value >> (i * 16)) & 0xFFFF);
      }
      break;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      // Using uint for proper denormal and NaN handling.
      color_uint[0] = uint32_t(clear_value);
      color_uint[1] = uint32_t(clear_value >> 32);
      break;
  }

  if (is_full) {
    bool is_exact = true;
    if (is_uint) {
      for (uint32_t i = 0; i < 4; ++i) {
        color_float[i] = float(color_uint[i]);
        // Numbers > 2^24 can't be represented with a step of 1 as floats, need
        // to clear by drawing a uint rectangle.
        is_exact &= uint64_t(color_float[i]) == color_uint[i];
      }
    }
    if (is_exact) {
      context->ClearRenderTargetView(render_target.rtv_load(), color_float);
      ++statistics_.fill_whole_clears;
      return;
    }
  }
  if (!UploadConstants(constants_small_[0].Get(),
                       is_uint ? static_cast<const void*>(color_uint)
                               : static_cast<const void*>(color_float),
                       sizeof(float) * 4)) {
    return;
  }
  uint32_t first_vertex;
  uint32_t vertex_count = UploadRectangles(first_vertex);
  if (!vertex_count) {
    return;
  }
  ID3D11RenderTargetView* rtv = render_target.rtv_load();
  ID3D11Buffer* constants = constants_small_[0].Get();
  context->OMSetRenderTargets(1, &rtv, nullptr);
  context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
  context->OMSetDepthStencilState(depth_disabled_state_.Get(), 0);
  context->PSSetShader(is_uint ? clear_uint_ps_.Get() : clear_float_ps_.Get(), nullptr, 0);
  context->PSSetConstantBuffers(0, 1, &constants);
  context->Draw(vertex_count, first_vertex);
  ++statistics_.transfer_draws;
  ++statistics_.fill_draws;
}

bool D3D11RenderTargetCache::GetDirectResolve(const draw_util::ResolveInfo& resolve_info,
                                              draw_util::ResolveCopyShaderIndex copy_shader,
                                              uint32_t dump_base, uint32_t dump_row_length_used,
                                              uint32_t dump_rows, uint32_t dump_pitch,
                                              DirectResolve& direct_out) {
  const bool is_fast = copy_shader == draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA ||
                       copy_shader == draw_util::ResolveCopyShaderIndex::kFast32bpp4xMSAA;
  if (!is_fast && copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const bool is_depth = resolve_info.IsCopyingDepth();
  const draw_util::ResolveEdramInfo& edram_info =
      is_depth ? resolve_info.depth_edram_info : resolve_info.color_edram_info;
  if (edram_info.format_is_64bpp) {
    return false;
  }

  // Everything must belong to one render target.
  GetResolveCopyRectanglesToDump(dump_base, dump_row_length_used, dump_rows, dump_pitch,
                                 dump_rectangles_);
  if (dump_rectangles_.size() != 1) {
    return false;
  }
  const ResolveCopyDumpRectangle& rectangle = dump_rectangles_.front();
  if (rectangle.row_first || rectangle.rows != dump_rows || rectangle.row_first_start ||
      rectangle.row_last_end != dump_row_length_used) {
    return false;
  }
  auto& source = *static_cast<D3D11RenderTarget*>(rectangle.render_target);
  const RenderTargetKey key = source.key();
  if (bool(key.is_depth) != is_depth || key.msaa_samples != edram_info.msaa_samples ||
      key.GetPitchTiles() != edram_info.pitch_tiles || key.Is64bpp() ||
      edram_info.base_tiles < key.base_tiles) {
    return false;
  }
  if (!contiguous_depth_ && is_depth && key.msaa_samples >= xenos::MsaaSamples::k4X) {
    // Would be more accurate than what's requested.
    return false;
  }

  DirectSource direct_source;
  if (is_depth) {
    if (key.GetDepthFormat() != xenos::DepthRenderTargetFormat::kD24S8) {
      return false;
    }
    direct_source = DirectSource::kD24S8;
  } else {
    const auto resolve_format = xenos::ColorRenderTargetFormat(edram_info.format);
    switch (GetColorOwnershipTransferDXGIFormat(key.GetColorFormat())) {
      case DXGI_FORMAT_R8G8B8A8_UNORM:
        if (resolve_format != xenos::ColorRenderTargetFormat::k_8_8_8_8 &&
            resolve_format != xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA) {
          return false;
        }
        direct_source = DirectSource::k8_8_8_8;
        break;
      case DXGI_FORMAT_R10G10B10A2_UNORM:
        if (resolve_format != xenos::ColorRenderTargetFormat::k_2_10_10_10 &&
            resolve_format != xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10) {
          return false;
        }
        direct_source = DirectSource::k2_10_10_10;
        break;
      case DXGI_FORMAT_R16G16_UINT:
        if (resolve_format != xenos::ColorRenderTargetFormat::k_16_16 &&
            resolve_format != xenos::ColorRenderTargetFormat::k_16_16_FLOAT) {
          return false;
        }
        direct_source = DirectSource::kUint2;
        break;
      case DXGI_FORMAT_R32_UINT:
        if (resolve_format != xenos::ColorRenderTargetFormat::k_32_FLOAT) {
          return false;
        }
        direct_source = DirectSource::kUint1;
        break;
      default:
        return false;
    }
  }

  // The rows of the resolve must also be rows in the render target.
  const uint32_t tile_width =
      xenos::kEdramTileWidthSamples >> uint32_t(key.msaa_samples >= xenos::MsaaSamples::k4X);
  const uint32_t tile_height =
      xenos::kEdramTileHeightSamples >> uint32_t(key.msaa_samples >= xenos::MsaaSamples::k2X);
  const uint32_t offset_tiles = edram_info.base_tiles - key.base_tiles;
  const uint32_t x = offset_tiles % key.GetPitchTiles() * tile_width +
                     (resolve_info.coordinate_info.edram_offset_x_div_8 << 3);
  const uint32_t y = offset_tiles / key.GetPitchTiles() * tile_height +
                     (resolve_info.coordinate_info.edram_offset_y_div_8 << 3);
  if (x + (resolve_info.coordinate_info.width_div_8 << 3) > key.GetPitchTiles() * tile_width) {
    return false;
  }

  const bool is_multisampled = key.msaa_samples != xenos::MsaaSamples::k1X;
  ID3D11ComputeShader* shader =
      resolve_direct_shaders_[is_fast][is_multisampled][size_t(direct_source)].Get();
  if (!shader) {
    return false;
  }
  direct_out.shader = shader;
  direct_out.source = &source;
  direct_out.source_offset[0] = x * draw_resolution_scale_x();
  direct_out.source_offset[1] = y * draw_resolution_scale_y();
  // On the guest, bit 0 is vertical, and bit 1 is horizontal.
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t host_sample =
        key.msaa_samples >= xenos::MsaaSamples::k4X
            ? ((i & 1) << 1) | (i >> 1)
            : draw_util::GetD3D10SampleIndexForGuest2xMSAA(i & 1, msaa_2x_supported_);
    direct_out.sample_map |= host_sample << (4 * i);
  }
  return true;
}

bool D3D11RenderTargetCache::DumpRenderTargets(uint32_t dump_base, uint32_t dump_row_length_used,
                                               uint32_t dump_rows, uint32_t dump_pitch,
                                               bool is_depth_read) {
  auto swap_columns = [&](const RenderTarget* render_target) {
    return bool(render_target->key().is_depth) != (contiguous_depth_ && is_depth_read);
  };
  GetResolveCopyRectanglesToDump(dump_base, dump_row_length_used, dump_rows, dump_pitch,
                                 dump_rectangles_);
  if (dump_rectangles_.empty()) {
    return true;
  }

  const bool use_residency = optimizations_.resident &&
      uint64_t(dump_rows) * dump_pitch <= EdramResidency::kTileCount &&
      std::none_of(dump_rectangles_.begin(), dump_rectangles_.end(), [](const auto& rectangle) {
        return rectangle.render_target->key().Is64bpp();
      });
  if (optimizations_.resident && !use_residency) resident_edram_.Reset();
  if (optimizations_.resolve && !optimizations_.resident) {
    // Skip what's already in the buffer from the previous dumps.
    auto for_each_tile = [&](const ResolveCopyDumpRectangle& rectangle, auto&& function) {
      ResolveCopyDumpRectangle::Dispatch dispatches[ResolveCopyDumpRectangle::kMaxDispatches];
      uint32_t dispatch_count =
          rectangle.GetDispatches(dump_pitch, dump_row_length_used, dispatches);
      for (uint32_t i = 0; i < dispatch_count; ++i) {
        for (uint32_t y = 0; y < dispatches[i].height_tiles; ++y) {
          for (uint32_t x = 0; x < dispatches[i].width_tiles; ++x) {
            function((dump_base + dispatches[i].offset + y * dump_pitch + x) &
                     (xenos::kEdramTileCount - 1));
          }
        }
      }
    };
    size_t count_before = dump_rectangles_.size();
    std::erase_if(dump_rectangles_, [&](const ResolveCopyDumpRectangle& rectangle) {
      const auto* render_target = static_cast<const D3D11RenderTarget*>(rectangle.render_target);
      const bool is_swapped = swap_columns(render_target);
      bool is_dumped = true;
      for_each_tile(rectangle, [&](uint32_t tile) {
        DumpedTile& dumped_tile = dumped_tiles_[tile];
        is_dumped &= dumped_tile.render_target == render_target &&
                     dumped_tile.content_serial == render_target->content_serial_ &&
                     dumped_tile.swap_columns == is_swapped;
        dumped_tile = {render_target, render_target->content_serial_, is_swapped};
      });
      return is_dumped;
    });
    statistics_.dumps_skipped += count_before - dump_rectangles_.size();
    if (dump_rectangles_.empty()) {
      return true;
    }
  }
  D3D11CommandProcessor::GpuPhaseScope gpu_phase(command_processor_, GpuTelemetry::kGpuDumps);

  // Gather the invocations and sort them to reduce state and binding switches.
  for (const ResolveCopyDumpRectangle& rectangle : dump_rectangles_) {
    static_cast<D3D11RenderTarget*>(rectangle.render_target)->SetTemporarySortIndex(UINT32_MAX);
  }
  dump_invocations_.clear();
  dump_invocations_.reserve(dump_rectangles_.size());
  uint32_t sort_index = 0;
  for (const ResolveCopyDumpRectangle& rectangle : dump_rectangles_) {
    auto& render_target = *static_cast<D3D11RenderTarget*>(rectangle.render_target);
    if (render_target.temporary_sort_index() == UINT32_MAX) {
      render_target.SetTemporarySortIndex(sort_index++);
    }
    DumpPipelineKey shader_key;
    shader_key.msaa_samples = render_target.key().msaa_samples;
    shader_key.resource_format = render_target.key().resource_format;
    shader_key.swap_columns = swap_columns(&render_target);
    shader_key.is_depth = render_target.key().is_depth;
    DumpInvocation invocation(rectangle, shader_key);
    ResolveCopyDumpRectangle::Dispatch dispatches[ResolveCopyDumpRectangle::kMaxDispatches];
    const uint32_t count = rectangle.GetDispatches(dump_pitch, dump_row_length_used, dispatches);
    for (uint32_t i = 0; i < count; ++i) {
      auto dispatch = dispatches[i];
      if (use_residency) {
        const uint64_t requested = uint64_t(dispatch.width_tiles) * dispatch.height_tiles;
        const auto dirty = resident_edram_.DirtyBounds(dump_base + dispatch.offset, dump_pitch,
            dispatch.width_tiles, dispatch.height_tiles, &render_target, shader_key.swap_columns);
        statistics_.resident_tiles_requested += requested;
        statistics_.resident_tiles_reused += requested - uint64_t(dirty.width) * dirty.height;
        if (dirty.Empty()) {
          ++statistics_.dumps_skipped;
          continue;
        }
        dispatch.offset += dirty.y * dump_pitch + dirty.x;
        dispatch.width_tiles = dirty.width;
        dispatch.height_tiles = dirty.height;
      }
      invocation.dispatches[invocation.dispatch_count++] = dispatch;
    }
    if (invocation.dispatch_count) dump_invocations_.push_back(invocation);
  }
  if (dump_invocations_.empty()) return true;
  std::sort(dump_invocations_.begin(), dump_invocations_.end());

  ID3D11DeviceContext* context = command_processor_.GetContext();
  // The sources may be the current render targets, and textures bound for output
  // can't be read.
  context->OMSetRenderTargets(0, nullptr, nullptr);
  InvalidateRenderTargetBindings();
  command_processor_.InvalidateGuestDrawState();
  ID3D11Buffer* constant_buffers[kDumpCbufferCount];
  for (uint32_t i = 0; i < kDumpCbufferCount; ++i) {
    constant_buffers[i] = constants_small_[i].Get();
  }
  context->CSSetConstantBuffers(0, kDumpCbufferCount, constant_buffers);

  bool all_shaders_available = true;
  const RenderTarget* last_source = nullptr;
  ID3D11ComputeShader* last_shader = nullptr;
  ID3D11UnorderedAccessView* last_uav = nullptr;
  for (const DumpInvocation& invocation : dump_invocations_) {
    const ResolveCopyDumpRectangle& rectangle = invocation.rectangle;
    auto& source = *static_cast<D3D11RenderTarget*>(rectangle.render_target);
    RenderTargetKey source_key = source.key();
    ID3D11ComputeShader* shader = GetOrCreateDumpShader(invocation.pipeline_key);
    if (!shader) {
      all_shaders_available = false;
      continue;
    }
    if (last_shader != shader) {
      last_shader = shader;
      context->CSSetShader(shader, nullptr, 0);
    }
    bool is_64bpp = source_key.Is64bpp();
    ID3D11UnorderedAccessView* uav = edram_uint_uavs_[size_t(is_64bpp)].Get();
    if (last_uav != uav) {
      last_uav = uav;
      context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    }
    if (last_source != &source) {
      last_source = &source;
      ID3D11ShaderResourceView* srvs[2] = {source.srv(), source.srv_stencil()};
      context->CSSetShaderResources(0, 2, srvs);
      DumpPitches pitches;
      pitches.dest_pitch = dump_pitch;
      pitches.source_pitch = source_key.GetPitchTiles();
      if (!UploadConstants(constants_small_[kDumpCbufferPitches].Get(), &pitches,
                           sizeof(pitches))) {
        all_shaders_available = false;
        break;
      }
    }
    DumpOffsets offsets;
    offsets.source_base_tiles = source_key.base_tiles;
    for (uint32_t i = 0; i < invocation.dispatch_count; ++i) {
      const auto& dispatch = invocation.dispatches[i];
      offsets.dispatch_first_tile = dump_base + dispatch.offset;
      if (!UploadConstants(constants_small_[kDumpCbufferOffsets].Get(), &offsets,
                           sizeof(offsets))) {
        all_shaders_available = false;
        break;
      }
      // Processing 40 x 16 x scale samples per dispatch (a 32bpp tile in two
      // dispatches at 1x1 scale, 64bpp in one dispatch).
      command_processor_.CountDispatch();
      context->Dispatch((dispatch.width_tiles * draw_resolution_scale_x()) << uint32_t(!is_64bpp),
                        dispatch.height_tiles * draw_resolution_scale_y(), 1);
      ++statistics_.dump_dispatches;
      if (use_residency) resident_edram_.Mark(dump_base + dispatch.offset, dump_pitch,
          dispatch.width_tiles, dispatch.height_tiles, &source, invocation.pipeline_key.swap_columns);
    }
  }
  command_processor_.UnbindComputeResources(2, 1, kDumpCbufferCount);
  if (!all_shaders_available) {
    dumped_tiles_ = {};
    resident_edram_.Reset();
  }
  return all_shaders_available;
}

}  // namespace rex::graphics::d3d11
