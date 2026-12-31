/**
 * @file        graphics/d3d11/command_processor_memory.cpp
 * @brief       Direct3D 11 memory export and CPU readback.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/graphics/d3d11/command_processor.h>

#include <algorithm>
#include <cstring>

#include <rex/cvar.h>
#include <rex/graphics/d3d11/dxbc_util.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/registers.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/perf/counter.h>

REXCVAR_DECLARE(bool, d3d11_readback_memexport);
REXCVAR_DECLARE(bool, readback_memexport_fast);
REXCVAR_DECLARE(bool, readback_resolve_half_pixel_offset);

namespace rex::graphics::d3d11 {

namespace {

// Pixel shader export is done through a copy of the destination, so it must be
// possible to have one. Guest exports are usually much smaller than a megabyte.
constexpr uint32_t kMaxPixelMemExportLength = 128 * 1024 * 1024;
constexpr uint64_t kReadbackBufferEvictionAgeFrames = 120;

enum MemExportUnsupportedReason : uint32_t {
  kMemExportUnsupportedPixelUnresolved = 1 << 0,
  kMemExportUnsupportedPixelTooLarge = 1 << 1,
  kMemExportUnsupportedTessellation = 1 << 2,
  kMemExportUnsupportedVertexCount = 1 << 3,
};

struct ResolveDownscaleConstants {
  uint32_t scale_x;
  uint32_t scale_y;
  uint32_t pixel_size_log2;
  uint32_t tile_count;
  uint32_t half_pixel_offset;
  uint32_t padding[3];
};

uint32_t GrowSize(uint32_t size) { return rex::align(size, uint32_t(64 * 1024)); }

}  // namespace

bool D3D11CommandProcessor::RequestMemExportRanges(
    const Shader& shader, std::vector<draw_util::MemExportRange>& ranges) {
  ranges.clear();
  draw_util::AddMemExportRanges(*register_file_, shader, ranges);
  for (const draw_util::MemExportRange& range : ranges) {
    if (!shared_memory_->RequestRange(range.base_address_dwords << 2, range.size_bytes)) {
      REXGPU_ERROR("Failed to request memexport stream at 0x{:08X} (size {}) in the shared memory",
                   range.base_address_dwords << 2, range.size_bytes);
      return false;
    }
  }
  if (ranges.empty()) {
    // The stream constants are invalid or dynamic. The destination may be
    // anywhere.
    telemetry_.Add(GpuTelemetry::kMemExportUnresolved);
    return shared_memory_->RequestRange(0, SharedMemory::kBufferSize);
  }
  return true;
}

ID3D11UnorderedAccessView* D3D11CommandProcessor::PreparePixelMemExport() {
  auto log_unsupported = [this](uint32_t reason, const char* message) {
    if (!(memexport_unsupported_logged_ & reason)) {
      memexport_unsupported_logged_ |= reason;
      REXGPU_ERROR("Direct3D 11: memory export from a pixel shader not performed: {}", message);
    }
  };
  if (memexport_ranges_pixel_.empty()) {
    log_unsupported(kMemExportUnsupportedPixelUnresolved, "the destination is not known");
    return nullptr;
  }
  uint32_t base = UINT32_MAX, end = 0;
  for (const draw_util::MemExportRange& range : memexport_ranges_pixel_) {
    base = std::min(base, range.base_address_dwords << 2);
    end = std::max(end, (range.base_address_dwords << 2) + range.size_bytes);
  }
  base &= ~UINT32_C(15);
  end = std::min(rex::align(end, UINT32_C(16)), SharedMemory::kBufferSize);
  uint32_t length = end - base;
  if (length > kMaxPixelMemExportLength) {
    log_unsupported(kMemExportUnsupportedPixelTooLarge, "the destinations are too far apart");
    return nullptr;
  }
  if (length > memexport_pixel_buffer_size_) {
    memexport_pixel_uav_.Reset();
    memexport_pixel_buffer_.Reset();
    memexport_pixel_buffer_size_ = 0;
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = GrowSize(length);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = desc.ByteWidth >> 2;
    uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (FAILED(GetDevice()->CreateBuffer(&desc, nullptr, &memexport_pixel_buffer_)) ||
        FAILED(GetDevice()->CreateUnorderedAccessView(memexport_pixel_buffer_.Get(), &uav_desc,
                                                      &memexport_pixel_uav_))) {
      REXGPU_ERROR("Failed to create a {} KB buffer for memory export from pixel shaders",
                   desc.ByteWidth >> 10);
      memexport_pixel_buffer_.Reset();
      return nullptr;
    }
    memexport_pixel_buffer_size_ = desc.ByteWidth;
  }
  memexport_pixel_base_ = base;
  memexport_pixel_length_ = length;
  // What's around the exported elements must be preserved when copying back.
  CopySharedMemoryToBuffer(memexport_pixel_buffer_.Get(), 0, base, length);
  if (system_constants_.memexport_pixel_base_bytes != base) {
    system_constants_.memexport_pixel_base_bytes = base;
    cbuffer_system_.up_to_date = false;
  }
  return memexport_pixel_uav_.Get();
}

void D3D11CommandProcessor::FinishPixelMemExport() {
  // Only the ranges, not what's between them, which could have been written by a
  // vertex shader in the same draw.
  for (const draw_util::MemExportRange& range : memexport_ranges_pixel_) {
    uint32_t address = range.base_address_dwords << 2;
    D3D11_BOX box = {address - memexport_pixel_base_, 0, 0,
                     address - memexport_pixel_base_ + range.size_bytes, 1, 1};
    GetContext()->CopySubresourceRegion(shared_memory_->GetBuffer(), 0, address, 0, 0,
                                        memexport_pixel_buffer_.Get(), 0, &box);
    telemetry_.Add(GpuTelemetry::kGpuCopyBytes, range.size_bytes);
  }
  telemetry_.Add(GpuTelemetry::kMemExportPixelDraws);
  CompleteMemExport(memexport_ranges_pixel_);
}

bool D3D11CommandProcessor::DispatchVertexMemExport(
    D3D11Shader& vertex_shader,
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result) {
  auto log_unsupported = [this](uint32_t reason, const char* message) {
    if (!(memexport_unsupported_logged_ & reason)) {
      memexport_unsupported_logged_ |= reason;
      REXGPU_ERROR("Direct3D 11: memory export from a vertex shader not performed: {}", message);
    }
  };
  if (primitive_processing_result.IsTessellated()) {
    log_unsupported(kMemExportUnsupportedTessellation,
                    "not supported in domain shaders on the feature level 11_0");
    return false;
  }
  uint32_t vertex_count = primitive_processing_result.host_draw_vertex_count;
  uint32_t group_count =
      (vertex_count + (kMemExportComputeGroupSize - 1)) / kMemExportComputeGroupSize;
  if (group_count > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) {
    log_unsupported(kMemExportUnsupportedVertexCount, "too many vertices");
    return false;
  }

  DxbcShaderTranslator::Modification modification =
      pipeline_cache_->GetCurrentVertexShaderModification(
          vertex_shader, Shader::HostVertexShaderType::kMemExportCompute, 0);
  auto& translation = *static_cast<D3D11Shader::D3D11Translation*>(
      vertex_shader.GetOrCreateTranslation(modification.value));
  if (!pipeline_cache_->EnsureShaderTranslated(translation)) {
    return false;
  }
  if (!RequestMemExportRanges(vertex_shader, memexport_ranges_vertex_)) {
    return false;
  }

  ID3D11Device* device = GetDevice();
  ID3D11DeviceContext* context = GetContext();

  // The index buffer may be a part of the shared memory, which will be bound for
  // writing.
  ID3D11ShaderResourceView* index_srv = nullptr;
  if (primitive_processing_result.index_buffer_type !=
      PrimitiveProcessor::ProcessedIndexBufferType::kNone) {
    ID3D11Buffer* index_buffer = nullptr;
    DXGI_FORMAT index_format;
    uint32_t index_offset = 0;
    if (!GetIndexBuffer(primitive_processing_result, index_buffer, index_format, index_offset)) {
      return false;
    }
    bool is_16_bit = index_format == DXGI_FORMAT_R16_UINT;
    uint32_t index_buffer_length = vertex_count * (is_16_bit ? 2 : 4);
    if (index_buffer_length > memexport_index_buffer_size_) {
      memexport_index_srv_16_.Reset();
      memexport_index_srv_32_.Reset();
      memexport_index_buffer_.Reset();
      memexport_index_buffer_size_ = 0;
      D3D11_BUFFER_DESC desc = {};
      desc.ByteWidth = GrowSize(index_buffer_length);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc_16 = {};
      srv_desc_16.Format = DXGI_FORMAT_R16_UINT;
      srv_desc_16.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      srv_desc_16.Buffer.NumElements = desc.ByteWidth >> 1;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc_32 = srv_desc_16;
      srv_desc_32.Format = DXGI_FORMAT_R32_UINT;
      srv_desc_32.Buffer.NumElements = desc.ByteWidth >> 2;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &memexport_index_buffer_)) ||
          FAILED(device->CreateShaderResourceView(memexport_index_buffer_.Get(), &srv_desc_16,
                                                  &memexport_index_srv_16_)) ||
          FAILED(device->CreateShaderResourceView(memexport_index_buffer_.Get(), &srv_desc_32,
                                                  &memexport_index_srv_32_))) {
        REXGPU_ERROR("Failed to create an index buffer for memory export");
        memexport_index_buffer_.Reset();
        return false;
      }
      memexport_index_buffer_size_ = desc.ByteWidth;
    }
    D3D11_BOX box = {index_offset, 0, 0, index_offset + index_buffer_length, 1, 1};
    context->CopySubresourceRegion(memexport_index_buffer_.Get(), 0, 0, 0, 0, index_buffer, 0,
                                   &box);
    telemetry_.Add(GpuTelemetry::kGpuCopyBytes, index_buffer_length);
    index_srv = is_16_bit ? memexport_index_srv_16_.Get() : memexport_index_srv_32_.Get();
  }

  // Constants. The shared memory is accessed as an unordered access view for both
  // reading and writing.
  uint32_t flags = system_constants_.flags;
  system_constants_.flags = flags | DxbcShaderTranslator::kSysFlag_SharedMemoryIsUAV;
  cbuffer_system_.up_to_date = false;
  bool constants_updated = UpdateConstantBuffers(&vertex_shader, nullptr);
  system_constants_.flags = flags;
  cbuffer_system_.up_to_date = false;
  // The float constants of the pixel shader were replaced with nothing.
  cbuffer_float_pixel_.up_to_date = false;
  if (!constants_updated || !GatherShaderResources(&vertex_shader)) {
    return false;
  }
  MemExportComputeConstants compute_constants = {};
  compute_constants.vertex_count = vertex_count;
  compute_constants.is_indexed = index_srv != nullptr;
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context->Map(cbuffer_compute_.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                          &mapped))) {
    return false;
  }
  std::memcpy(mapped.pData, &compute_constants, sizeof(compute_constants));
  context->Unmap(cbuffer_compute_.buffer.Get(), 0);

  UnbindSharedMemoryFromGraphics();
  if (cbuffer_ring_) {
    cbuffer_ring_bound_[kConstantStageCompute].fill(UINT32_MAX);
    BindConstantRing(kConstantStageCompute);
  } else {
    ID3D11Buffer* cbuffers[kCbufferCount] = {
        cbuffer_system_.buffer.Get(), cbuffer_float_vertex_.buffer.Get(),
        cbuffer_bool_loop_.buffer.Get(), cbuffer_fetch_.buffer.Get()};
    context->CSSetConstantBuffers(0, kCbufferCount, cbuffers);
  }
  ID3D11Buffer* compute_cbuffer = cbuffer_compute_.buffer.Get();
  context->CSSetConstantBuffers(kMemExportComputeConstantsRegister, 1, &compute_cbuffer);
  // Can't be bound for reading at the same time.
  srvs_scratch_[0] = nullptr;
  context->CSSetShaderResources(0, UINT(srvs_scratch_.size()), srvs_scratch_.data());
  context->CSSetShaderResources(kMemExportComputeIndexBufferRegister, 1, &index_srv);
  if (!samplers_scratch_.empty()) {
    context->CSSetSamplers(0, UINT(samplers_scratch_.size()), samplers_scratch_.data());
  }
  ID3D11UnorderedAccessView* shared_memory_uav = shared_memory_->GetRawUAV();
  context->CSSetUnorderedAccessViews(0, 1, &shared_memory_uav, nullptr);
  context->CSSetShader(translation.compute_shader(), nullptr, 0);
  context->Dispatch(group_count, 1, 1);
  CountDispatch();
  UnbindComputeResources(uint32_t(srvs_scratch_.size()), 1, kCbufferCount);
  ID3D11ShaderResourceView* null_srv = nullptr;
  context->CSSetShaderResources(kMemExportComputeIndexBufferRegister, 1, &null_srv);
  InvalidateGuestDrawState();

  telemetry_.Add(GpuTelemetry::kMemExportVertexDraws);
  CompleteMemExport(memexport_ranges_vertex_);
  return true;
}

void D3D11CommandProcessor::CompleteMemExport(
    const std::vector<draw_util::MemExportRange>& ranges) {
  render_target_cache_->OnGuestMemoryWrittenByGpu();
  if (ranges.empty()) {
    // Unknown destinations - keep the invalidation conservative.
    shared_memory_->RangeWrittenByGpu(0, SharedMemory::kBufferSize);
    return;
  }
  for (const draw_util::MemExportRange& range : ranges) {
    shared_memory_->RangeWrittenByGpu(range.base_address_dwords << 2, range.size_bytes);
    telemetry_.Add(GpuTelemetry::kMemExportBytes, range.size_bytes);
  }
  if (!IsReadbackMemexportEnabled(REXCVAR_GET(d3d11_readback_memexport))) {
    return;
  }
  if (REXCVAR_GET(readback_memexport_fast)) {
    ReadbackMemExportDelayed(ranges);
  } else {
    // There's no need to wait for every draw, as the guest can't rely on the data
    // being in the memory until the GPU says that it's done.
    for (const draw_util::MemExportRange& range : ranges) {
      ScheduleReadback(range.base_address_dwords << 2, range.size_bytes);
    }
  }
}

bool D3D11CommandProcessor::EnsureReadbackBuffer(Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer,
                                                 uint32_t& buffer_size, uint32_t size) {
  if (buffer && size <= buffer_size) {
    return true;
  }
  buffer.Reset();
  buffer_size = 0;
  D3D11_BUFFER_DESC desc = {};
  desc.ByteWidth = GrowSize(size);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(GetDevice()->CreateBuffer(&desc, nullptr, &buffer))) {
    REXGPU_ERROR("Failed to create a {} KB readback buffer", desc.ByteWidth >> 10);
    return false;
  }
  buffer_size = desc.ByteWidth;
  return true;
}

const uint8_t* D3D11CommandProcessor::MapReadbackBuffer(ID3D11Buffer* buffer) {
  ID3D11DeviceContext* context = GetContext();
  D3D11_MAPPED_SUBRESOURCE mapped;
  HRESULT result = context->Map(buffer, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    telemetry_.Add(GpuTelemetry::kReadbackWaits);
    PROFILE_CMD_BUFFER_STALL();
    GpuTelemetry::ScopedTimer timer(telemetry_, GpuTelemetry::kReadbackWaitMicroseconds);
    result = context->Map(buffer, 0, D3D11_MAP_READ, 0, &mapped);
  }
  if (FAILED(result)) {
    CheckDeviceLost();
    return nullptr;
  }
  return static_cast<const uint8_t*>(mapped.pData);
}

void D3D11CommandProcessor::CopySharedMemoryToBuffer(ID3D11Buffer* destination,
                                                     uint32_t destination_offset, uint32_t address,
                                                     uint32_t length) {
  D3D11_BOX box = {address, 0, 0, address + length, 1, 1};
  GetContext()->CopySubresourceRegion(destination, 0, destination_offset, 0, 0,
                                      shared_memory_->GetBuffer(), 0, &box);
  telemetry_.Add(GpuTelemetry::kGpuCopyBytes, length);
}

void D3D11CommandProcessor::ReadbackMemExportDelayed(
    const std::vector<draw_util::MemExportRange>& ranges) {
  uint32_t total_size = 0;
  for (const draw_util::MemExportRange& range : ranges) {
    total_size += range.size_bytes;
  }
  if (!total_size) {
    return;
  }
  ReadbackBuffer& readback =
      memexport_readback_buffers_[(uint64_t(ranges.front().base_address_dwords) << 32) |
                                  total_size];
  readback.last_used_frame = frame_current_;
  uint32_t write_index = readback.current_index;
  uint32_t read_index = write_index ^ 1;
  if (!EnsureReadbackBuffer(readback.buffers[write_index], readback.sizes[write_index],
                            total_size)) {
    return;
  }
  uint32_t offset = 0;
  for (const draw_util::MemExportRange& range : ranges) {
    CopySharedMemoryToBuffer(readback.buffers[write_index].Get(), offset,
                             range.base_address_dwords << 2, range.size_bytes);
    offset += range.size_bytes;
  }
  readback.written_sizes[write_index] = total_size;
  readback.current_index = read_index;

  // Take what was written the previous time if it's already available, or wait for
  // the current data otherwise.
  uint32_t source_index = read_index;
  ID3D11DeviceContext* context = GetContext();
  D3D11_MAPPED_SUBRESOURCE mapped;
  const uint8_t* source = nullptr;
  if (readback.buffers[read_index] && readback.written_sizes[read_index] == total_size &&
      SUCCEEDED(context->Map(readback.buffers[read_index].Get(), 0, D3D11_MAP_READ,
                             D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
    source = static_cast<const uint8_t*>(mapped.pData);
  } else {
    source_index = write_index;
    source = MapReadbackBuffer(readback.buffers[write_index].Get());
  }
  if (!source) {
    return;
  }
  telemetry_.Add(GpuTelemetry::kReadbackBytes, total_size);
  offset = 0;
  for (const draw_util::MemExportRange& range : ranges) {
    std::memcpy(memory_->TranslatePhysical(range.base_address_dwords << 2), source + offset,
                range.size_bytes);
    offset += range.size_bytes;
  }
  context->Unmap(readback.buffers[source_index].Get(), 0);
}

bool D3D11CommandProcessor::CopyResolveForReadback(ID3D11Buffer* readback_buffer, uint32_t address,
                                                   uint32_t length) {
  if (!texture_cache_->IsDrawResolutionScaled()) {
    CopySharedMemoryToBuffer(readback_buffer, 0, address, length);
    return true;
  }

  if (!resolve_downscale_cs_) {
    return false;
  }
  const FormatInfo* format_info = FormatInfo::Get(
      uint32_t(register_file_->Get<reg::RB_COPY_DEST_INFO>().copy_dest_format));
  uint32_t pixel_size_log2;
  if (!rex::bit_scan_forward(format_info->bits_per_pixel >> 3, &pixel_size_log2) ||
      pixel_size_log2 > 3) {
    return false;
  }
  uint32_t tile_count = length / (UINT32_C(32 * 32) << pixel_size_log2);
  if (!tile_count || tile_count > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) {
    return false;
  }
  ID3D11ShaderResourceView* source_srv = texture_cache_->GetScaledResolveRawSRV(address, length);
  if (!source_srv) {
    return false;
  }
  if (length > resolve_downscale_buffer_size_) {
    resolve_downscale_uav_.Reset();
    resolve_downscale_buffer_.Reset();
    resolve_downscale_buffer_size_ = 0;
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = GrowSize(length);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = desc.ByteWidth >> 2;
    uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (FAILED(GetDevice()->CreateBuffer(&desc, nullptr, &resolve_downscale_buffer_)) ||
        FAILED(GetDevice()->CreateUnorderedAccessView(resolve_downscale_buffer_.Get(), &uav_desc,
                                                      &resolve_downscale_uav_))) {
      REXGPU_ERROR("Failed to create a {} KB resolve downscale buffer", desc.ByteWidth >> 10);
      resolve_downscale_buffer_.Reset();
      return false;
    }
    resolve_downscale_buffer_size_ = desc.ByteWidth;
  }

  ID3D11DeviceContext* context = GetContext();
  ResolveDownscaleConstants constants = {};
  constants.scale_x = texture_cache_->draw_resolution_scale_x();
  constants.scale_y = texture_cache_->draw_resolution_scale_y();
  constants.pixel_size_log2 = pixel_size_log2;
  constants.tile_count = tile_count;
  constants.half_pixel_offset = REXCVAR_GET(readback_resolve_half_pixel_offset);
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context->Map(cbuffer_compute_.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                          &mapped))) {
    return false;
  }
  std::memcpy(mapped.pData, &constants, sizeof(constants));
  context->Unmap(cbuffer_compute_.buffer.Get(), 0);
  ID3D11Buffer* cbuffer = cbuffer_compute_.buffer.Get();
  ID3D11UnorderedAccessView* dest_uav = resolve_downscale_uav_.Get();
  context->CSSetShader(resolve_downscale_cs_.Get(), nullptr, 0);
  context->CSSetConstantBuffers(0, 1, &cbuffer);
  context->CSSetShaderResources(0, 1, &source_srv);
  context->CSSetUnorderedAccessViews(0, 1, &dest_uav, nullptr);
  context->Dispatch(tile_count, 1, 1);
  CountDispatch();
  UnbindComputeResources(1, 1, 1);
  InvalidateGuestDrawState();
  // Only whole tiles are downscaled.
  D3D11_BOX box = {0, 0, 0, tile_count * (UINT32_C(32 * 32) << pixel_size_log2), 1, 1};
  context->CopySubresourceRegion(readback_buffer, 0, 0, 0, 0, resolve_downscale_buffer_.Get(), 0,
                                 &box);
  telemetry_.Add(GpuTelemetry::kGpuCopyBytes, box.right);
  return true;
}

void D3D11CommandProcessor::ReadbackResolve(uint32_t address, uint32_t length,
                                            ReadbackResolveMode mode) {
  uint8_t* destination = memory_->TranslatePhysical(address);
  if (!destination) {
    return;
  }
  if (mode == ReadbackResolveMode::kFull && !texture_cache_->IsDrawResolutionScaled()) {
    ScheduleReadback(address, length);
    return;
  }
  ReadbackBuffer& readback =
      resolve_readback_buffers_[(uint64_t(address) << 32) | uint64_t(length)];
  readback.last_used_frame = frame_current_;
  uint32_t write_index = readback.current_index;
  if (!EnsureReadbackBuffer(readback.buffers[write_index], readback.sizes[write_index], length) ||
      !CopyResolveForReadback(readback.buffers[write_index].Get(), address, length)) {
    return;
  }
  readback.written_sizes[write_index] = length;
  uint32_t read_index = write_index;
  bool copy = true;
  if (mode == ReadbackResolveMode::kFast || mode == ReadbackResolveMode::kSome) {
    if (readback.written_sizes[write_index ^ 1] == length) {
      read_index = write_index ^ 1;
      copy = mode == ReadbackResolveMode::kFast;
    }
    readback.current_index = write_index ^ 1;
  }
  if (!copy) {
    return;
  }
  const uint8_t* source = MapReadbackBuffer(readback.buffers[read_index].Get());
  if (!source) {
    return;
  }
  std::memcpy(destination, source, length);
  GetContext()->Unmap(readback.buffers[read_index].Get(), 0);
  telemetry_.Add(GpuTelemetry::kReadbackBytes, length);
}

void D3D11CommandProcessor::ScheduleReadback(uint32_t address, uint32_t length) {
  if (!length) {
    return;
  }
  uint32_t end = address + length;
  auto first = std::lower_bound(
      scheduled_readbacks_.begin(), scheduled_readbacks_.end(), address,
      [](const std::pair<uint32_t, uint32_t>& range, uint32_t value) {
        return range.first + range.second < value;
      });
  auto last = first;
  while (last != scheduled_readbacks_.end() && last->first <= end) {
    address = std::min(address, last->first);
    end = std::max(end, last->first + last->second);
    ++last;
  }
  first = scheduled_readbacks_.erase(first, last);
  scheduled_readbacks_.emplace(first, address, end - address);
}

void D3D11CommandProcessor::FlushScheduledReadbacks() {
  if (scheduled_readbacks_.empty() || device_lost_) {
    return;
  }
  uint64_t total_size = 0;
  for (const auto& range : scheduled_readbacks_) {
    total_size += range.second;
  }
  if (total_size <= SharedMemory::kBufferSize &&
      EnsureReadbackBuffer(scheduled_readback_buffer_, scheduled_readback_buffer_size_,
                           uint32_t(total_size))) {
    uint32_t offset = 0;
    for (const auto& range : scheduled_readbacks_) {
      CopySharedMemoryToBuffer(scheduled_readback_buffer_.Get(), offset, range.first,
                               range.second);
      offset += range.second;
    }
    if (const uint8_t* source = MapReadbackBuffer(scheduled_readback_buffer_.Get())) {
      offset = 0;
      for (const auto& range : scheduled_readbacks_) {
        std::memcpy(memory_->TranslatePhysical(range.first), source + offset, range.second);
        offset += range.second;
      }
      GetContext()->Unmap(scheduled_readback_buffer_.Get(), 0);
      telemetry_.Add(GpuTelemetry::kReadbackBytes, total_size);
    }
  }
  scheduled_readbacks_.clear();
}

void D3D11CommandProcessor::EvictOldReadbackBuffers() {
  for (ReadbackBufferMap* map : {&memexport_readback_buffers_, &resolve_readback_buffers_}) {
    std::erase_if(*map, [this](const ReadbackBufferMap::value_type& entry) {
      if (residency_pressure_) {
        return entry.second.last_used_frame <= frame_completed_ &&
               entry.second.last_used_frame + 30 < frame_current_;
      }
      return entry.second.last_used_frame + kReadbackBufferEvictionAgeFrames < frame_current_;
    });
  }
}

}  // namespace rex::graphics::d3d11
