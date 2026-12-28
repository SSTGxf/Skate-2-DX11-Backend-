/**
 * @file        ui/d3d11/d3d11_fsr.cpp
 * @brief       AMD FidelityFX Super Resolution 1.0 on Direct3D 11.0
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cstring>

#include <rex/logging.h>
#include <rex/ui/d3d11/d3d11_fsr.h>

// AMD's code for the constants, the same headers as in the shaders.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include <cmath>
#define A_CPU 1
#include "../../../thirdparty/FidelityFX-FSR/ffx-fsr/ffx_a.h"
#include "../../../thirdparty/FidelityFX-FSR/ffx-fsr/ffx_fsr1.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace rex::ui::d3d11 {

namespace shaders {
#include "ui/shaders/bytecode/d3d11_5_0/fsr.h"
}  // namespace shaders

namespace {
constexpr DXGI_FORMAT kIntermediateFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr uint32_t kIntermediateBytesPerPixel = 4;
}  // namespace

bool D3D11Fsr::Initialize(ID3D11Device* device) {
  device_ = device;
  if (FAILED(device->CreateVertexShader(shaders::fsr_fullscreen_vs,
                                        sizeof(shaders::fsr_fullscreen_vs), nullptr,
                                        &vertex_shader_)) ||
      FAILED(device->CreatePixelShader(shaders::fsr_easu_ps, sizeof(shaders::fsr_easu_ps), nullptr,
                                       &easu_ps_)) ||
      FAILED(device->CreatePixelShader(shaders::fsr_rcas_ps, sizeof(shaders::fsr_rcas_ps), nullptr,
                                       &rcas_ps_)) ||
      FAILED(device->CreatePixelShader(shaders::fsr_copy_ps, sizeof(shaders::fsr_copy_ps), nullptr,
                                       &copy_ps_))) {
    REXLOG_ERROR("D3D11Fsr: Failed to create the shaders");
    return false;
  }
  UINT format_support = 0;
  is_uav_supported_ =
      SUCCEEDED(device->CheckFormatSupport(kIntermediateFormat, &format_support)) &&
      (format_support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) &&
      SUCCEEDED(device->CreateComputeShader(shaders::fsr_easu_8x8_cs,
                                            sizeof(shaders::fsr_easu_8x8_cs), nullptr,
                                            &easu_cs_[0])) &&
      SUCCEEDED(device->CreateComputeShader(shaders::fsr_easu_16x16_cs,
                                            sizeof(shaders::fsr_easu_16x16_cs), nullptr,
                                            &easu_cs_[1]));

  D3D11_SAMPLER_DESC sampler_desc = {};
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.MaxAnisotropy = 1;
  sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  D3D11_RASTERIZER_DESC rasterizer_desc = {};
  rasterizer_desc.FillMode = D3D11_FILL_SOLID;
  rasterizer_desc.CullMode = D3D11_CULL_NONE;
  rasterizer_desc.DepthClipEnable = TRUE;
  D3D11_BUFFER_DESC constants_desc = {};
  static_assert(sizeof(Constants) % 16 == 0);
  constants_desc.ByteWidth = sizeof(Constants);
  constants_desc.Usage = D3D11_USAGE_DYNAMIC;
  constants_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  constants_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(device->CreateSamplerState(&sampler_desc, &sampler_)) ||
      FAILED(device->CreateRasterizerState(&rasterizer_desc, &rasterizer_state_)) ||
      FAILED(device->CreateBuffer(&constants_desc, nullptr, &constants_))) {
    REXLOG_ERROR("D3D11Fsr: Failed to create the state objects");
    return false;
  }

  for (Measurement& measurement : measurements_) {
    D3D11_QUERY_DESC query_desc = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    bool is_created = SUCCEEDED(device->CreateQuery(&query_desc, &measurement.disjoint));
    query_desc.Query = D3D11_QUERY_TIMESTAMP;
    for (auto& timestamp : measurement.timestamps) {
      is_created &= SUCCEEDED(device->CreateQuery(&query_desc, &timestamp));
    }
    if (!is_created) {
      // Works without it.
      measurement = {};
    }
  }
  return true;
}

bool D3D11Fsr::IsUseful(uint32_t source_width, uint32_t source_height, uint32_t dest_width,
                        uint32_t dest_height, const Settings& settings) {
  if (!source_width || !source_height || dest_width < source_width ||
      dest_height < source_height) {
    return false;
  }
  // RCAS also works alone.
  return dest_width > source_width || dest_height > source_height || settings.is_rcas_enabled;
}

bool D3D11Fsr::EnsureTexture(Texture& texture, uint32_t width, uint32_t height) {
  if (texture.texture && texture.width == width && texture.height == height) {
    return true;
  }
  auto memory = [](const Texture& t) {
    return t.texture ? uint64_t(t.width) * t.height * kIntermediateBytesPerPixel : 0;
  };
  // The old one first, not to need the memory for both.
  stats_memory_bytes_.fetch_sub(memory(texture), std::memory_order_relaxed);
  texture = {};
  Texture created;
  created.width = width;
  created.height = height;
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = kIntermediateFormat;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET |
                   (is_uav_supported_ ? D3D11_BIND_UNORDERED_ACCESS : 0);
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &created.texture)) ||
      FAILED(device_->CreateShaderResourceView(created.texture.Get(), nullptr, &created.srv)) ||
      FAILED(device_->CreateRenderTargetView(created.texture.Get(), nullptr, &created.rtv)) ||
      (is_uav_supported_ &&
       FAILED(device_->CreateUnorderedAccessView(created.texture.Get(), nullptr, &created.uav)))) {
    REXLOG_ERROR("D3D11Fsr: Failed to create a {}x{} texture", width, height);
    return false;
  }
  texture = std::move(created);
  stats_memory_bytes_.fetch_add(memory(texture), std::memory_order_relaxed);
  return true;
}

void D3D11Fsr::ReleaseTextures() {
  textures_ = {};
  stats_memory_bytes_.store(0, std::memory_order_relaxed);
}

bool D3D11Fsr::UpdateConstants(ID3D11DeviceContext* context, const Constants& constants) {
  D3D11_MAPPED_SUBRESOURCE mapping;
  if (FAILED(context->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapping))) {
    return false;
  }
  std::memcpy(mapping.pData, &constants, sizeof(constants));
  context->Unmap(constants_.Get(), 0);
  return true;
}

void D3D11Fsr::DrawRectangle(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
                             ID3D11ShaderResourceView* source, const Destination& destination) {
  // The source may still be bound for writing, and the destination for reading.
  ID3D11ShaderResourceView* const null_srv = nullptr;
  context->PSSetShaderResources(0, 1, &null_srv);
  context->OMSetRenderTargets(1, &destination.rtv, nullptr);
  context->PSSetShaderResources(0, 1, &source);
  D3D11_VIEWPORT viewport = {};
  viewport.TopLeftX = float(destination.x);
  viewport.TopLeftY = float(destination.y);
  viewport.Width = float(destination.width);
  viewport.Height = float(destination.height);
  viewport.MaxDepth = 1.0f;
  context->RSSetViewports(1, &viewport);
  context->PSSetShader(shader, nullptr, 0);
  context->Draw(3, 0);
}

bool D3D11Fsr::Draw(ID3D11DeviceContext* context, const Image& source,
                    const Destination& destination, const Settings& settings) {
  if (!device_ || !IsUseful(source.width, source.height, destination.width, destination.height,
                            settings)) {
    return false;
  }
  const bool is_compute = settings.path != Path::kPixel && is_uav_supported_;

  // The sizes after each step.
  uint32_t pass_count = 0;
  uint32_t widths[kMaxEasuPasses], heights[kMaxEasuPasses];
  for (uint32_t width = source.width, height = source.height;
       width < destination.width || height < destination.height; ++pass_count) {
    const bool is_last = pass_count + 1 == kMaxEasuPasses;
    width = is_last ? destination.width : std::min(width * 2, destination.width);
    height = is_last ? destination.height : std::min(height * 2, destination.height);
    widths[pass_count] = width;
    heights[pass_count] = height;
  }
  // The last EASU pass can draw to the destination.
  const uint32_t texture_count =
      pass_count - uint32_t(pass_count && !settings.is_rcas_enabled && !is_compute);
  for (uint32_t i = 0; i < texture_count; ++i) {
    if (!EnsureTexture(textures_[i], widths[i], heights[i])) {
      ReleaseTextures();
      return false;
    }
  }

  Measurement* measurement = &measurements_[next_measurement_];
  if (!measurement->disjoint || measurement->is_pending) {
    measurement = nullptr;
  } else {
    next_measurement_ = (next_measurement_ + 1) % uint32_t(measurements_.size());
    context->Begin(measurement->disjoint.Get());
    context->End(measurement->timestamps[0].Get());
  }

  ID3D11Buffer* const constants_buffer = constants_.Get();
  ID3D11SamplerState* const sampler = sampler_.Get();
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(vertex_shader_.Get(), nullptr, 0);
  context->RSSetState(rasterizer_state_.Get());
  context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
  context->OMSetDepthStencilState(nullptr, 0);
  context->PSSetConstantBuffers(0, 1, &constants_buffer);
  context->PSSetSamplers(0, 1, &sampler);

  Constants constants = {};
  FsrRcasCon(constants.rcas, settings.sharpness);

  Image image = source;
  for (uint32_t i = 0; i < pass_count; ++i) {
    FsrEasuCon(constants.easu[0], constants.easu[1], constants.easu[2], constants.easu[3],
               float(image.width), float(image.height), float(image.width), float(image.height),
               float(widths[i]), float(heights[i]));
    constants.output_size[0] = widths[i];
    constants.output_size[1] = heights[i];
    const bool is_to_destination = i >= texture_count;
    constants.output_offset[0] = is_to_destination ? destination.x : 0;
    constants.output_offset[1] = is_to_destination ? destination.y : 0;
    UpdateConstants(context, constants);
    if (is_to_destination) {
      DrawRectangle(context, easu_ps_.Get(), image.srv, destination);
      break;
    }
    if (is_compute) {
      const uint32_t group_size = settings.path == Path::kCompute16x16 ? 16 : 8;
      ID3D11ShaderResourceView* const null_srv = nullptr;
      ID3D11UnorderedAccessView* const null_uav = nullptr;
      context->OMSetRenderTargets(0, nullptr, nullptr);
      context->PSSetShaderResources(0, 1, &null_srv);
      context->CSSetShader(easu_cs_[group_size == 16].Get(), nullptr, 0);
      context->CSSetConstantBuffers(0, 1, &constants_buffer);
      context->CSSetSamplers(0, 1, &sampler);
      context->CSSetShaderResources(0, 1, &image.srv);
      context->CSSetUnorderedAccessViews(0, 1, textures_[i].uav.GetAddressOf(), nullptr);
      context->Dispatch((widths[i] + group_size - 1) / group_size,
                        (heights[i] + group_size - 1) / group_size, 1);
      context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
      context->CSSetShaderResources(0, 1, &null_srv);
    } else {
      DrawRectangle(context, easu_ps_.Get(), image.srv,
                    {textures_[i].rtv.Get(), 0, 0, widths[i], heights[i]});
    }
    image = {textures_[i].srv.Get(), widths[i], heights[i]};
  }
  if (measurement) {
    context->End(measurement->timestamps[1].Get());
  }
  if (texture_count == pass_count) {
    constants.output_offset[0] = destination.x;
    constants.output_offset[1] = destination.y;
    constants.output_size[0] = destination.width;
    constants.output_size[1] = destination.height;
    UpdateConstants(context, constants);
    DrawRectangle(context, settings.is_rcas_enabled ? rcas_ps_.Get() : copy_ps_.Get(), image.srv,
                  destination);
  }
  if (measurement) {
    context->End(measurement->timestamps[2].Get());
    context->End(measurement->disjoint.Get());
    measurement->is_pending = true;
  }
  return true;
}

void D3D11Fsr::UpdateStatistics(ID3D11DeviceContext* immediate_context) {
  for (Measurement& measurement : measurements_) {
    if (!measurement.is_pending) {
      continue;
    }
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint;
    HRESULT result = immediate_context->GetData(measurement.disjoint.Get(), &disjoint,
                                                sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (result == S_FALSE) {
      continue;
    }
    UINT64 timestamps[3] = {};
    for (size_t i = 0; i < 3 && result == S_OK; ++i) {
      result = immediate_context->GetData(measurement.timestamps[i].Get(), &timestamps[i],
                                          sizeof(timestamps[i]), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    }
    if (result == S_FALSE) {
      continue;
    }
    measurement.is_pending = false;
    if (result != S_OK || disjoint.Disjoint || !disjoint.Frequency ||
        timestamps[1] < timestamps[0] || timestamps[2] < timestamps[1]) {
      continue;
    }
    const double nanoseconds = 1e9 / double(disjoint.Frequency);
    stats_easu_nanoseconds_.fetch_add(uint64_t(double(timestamps[1] - timestamps[0]) * nanoseconds),
                                      std::memory_order_relaxed);
    stats_rcas_nanoseconds_.fetch_add(uint64_t(double(timestamps[2] - timestamps[1]) * nanoseconds),
                                      std::memory_order_relaxed);
    stats_frames_.fetch_add(1, std::memory_order_relaxed);
  }
}

D3D11Fsr::Statistics D3D11Fsr::GetStatistics() const {
  Statistics statistics;
  statistics.frames = stats_frames_.load(std::memory_order_relaxed);
  statistics.easu_nanoseconds = stats_easu_nanoseconds_.load(std::memory_order_relaxed);
  statistics.rcas_nanoseconds = stats_rcas_nanoseconds_.load(std::memory_order_relaxed);
  statistics.memory_bytes = stats_memory_bytes_.load(std::memory_order_relaxed);
  return statistics;
}

}  // namespace rex::ui::d3d11
