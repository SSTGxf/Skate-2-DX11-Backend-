/**
 * @file        graphics/d3d11/shared_memory.cpp
 * @brief       Direct3D 11 guest physical memory mirror.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Derived from the Direct3D 11 backend of ShiftGlue, which is based on the
 *              Direct3D 12 backend of Xenia, Copyright 2022 Ben Vanik (BSD license).
 */

#include <rex/graphics/d3d11/shared_memory.h>

#include <algorithm>
#include <cstring>

#include <rex/graphics/d3d11/command_processor.h>
#include <rex/logging.h>

namespace rex::graphics::d3d11 {

D3D11SharedMemory::D3D11SharedMemory(D3D11CommandProcessor& command_processor,
                                     memory::Memory& memory)
    : SharedMemory(memory), command_processor_(command_processor) {}

D3D11SharedMemory::~D3D11SharedMemory() { Shutdown(true); }

bool D3D11SharedMemory::Initialize() {
  InitializeCommon();

  ID3D11Device* device = command_processor_.GetDevice();

  D3D11_BUFFER_DESC buffer_desc = {};
  buffer_desc.ByteWidth = kBufferSize;
  buffer_desc.Usage = D3D11_USAGE_DEFAULT;
  // Guest DMA index buffers are read from the mirror directly.
  buffer_desc.BindFlags =
      D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_INDEX_BUFFER;
  buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
  if (FAILED(device->CreateBuffer(&buffer_desc, nullptr, &buffer_))) {
    // A single resource may be at most max(128 MB, a quarter of the dedicated
    // video memory), so the full mirror needs at least 2 GB of it.
    REXGPU_ERROR(
        "Shared memory: Failed to create the {} MB buffer (Direct3D 11 limits one "
        "resource to a quarter of the video memory, so this needs 2 GB of it)",
        kBufferSize >> 20);
    Shutdown();
    return false;
  }

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
  srv_desc.BufferEx.FirstElement = 0;
  srv_desc.BufferEx.NumElements = kBufferSize >> 2;
  srv_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
  if (FAILED(device->CreateShaderResourceView(buffer_.Get(), &srv_desc, &raw_srv_))) {
    REXGPU_ERROR("Shared memory: Failed to create the raw SRV");
    Shutdown();
    return false;
  }
  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
  uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
  uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
  uav_desc.Buffer.FirstElement = 0;
  uav_desc.Buffer.NumElements = kBufferSize >> 2;
  uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
  if (FAILED(device->CreateUnorderedAccessView(buffer_.Get(), &uav_desc, &raw_uav_))) {
    REXGPU_ERROR("Shared memory: Failed to create the raw UAV");
    Shutdown();
    return false;
  }
  static constexpr DXGI_FORMAT kUintFormats[] = {
      DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32B32A32_UINT};
  for (uint32_t i = 0; i < 3; ++i) {
    D3D11_SHADER_RESOURCE_VIEW_DESC typed_srv_desc = {};
    typed_srv_desc.Format = kUintFormats[i];
    typed_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    typed_srv_desc.Buffer.FirstElement = 0;
    typed_srv_desc.Buffer.NumElements = kBufferSize >> (2 + i);
    if (FAILED(device->CreateShaderResourceView(buffer_.Get(), &typed_srv_desc, &uint_srvs_[i]))) {
      REXGPU_ERROR("Shared memory: Failed to create a typed SRV");
      Shutdown();
      return false;
    }
    D3D11_UNORDERED_ACCESS_VIEW_DESC typed_uav_desc = {};
    typed_uav_desc.Format = kUintFormats[i];
    typed_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    typed_uav_desc.Buffer.FirstElement = 0;
    typed_uav_desc.Buffer.NumElements = kBufferSize >> (2 + i);
    if (FAILED(device->CreateUnorderedAccessView(buffer_.Get(), &typed_uav_desc, &uint_uavs_[i]))) {
      REXGPU_ERROR("Shared memory: Failed to create a typed UAV");
      Shutdown();
      return false;
    }
  }
  return true;
}

void D3D11SharedMemory::Shutdown(bool from_destructor) {
  for (auto& view : uint_uavs_) {
    view.Reset();
  }
  for (auto& view : uint_srvs_) {
    view.Reset();
  }
  for (auto& slot : staging_) slot.Reset();
  staging_next_ = 0;
  raw_uav_.Reset();
  raw_srv_.Reset();
  buffer_.Reset();
  // From the destructor, the SharedMemory destructor calls ShutdownCommon.
  if (!from_destructor) {
    ShutdownCommon();
  }
}

ID3D11ShaderResourceView* D3D11SharedMemory::GetUintPow2SRV(
    uint32_t element_size_bytes_log2) const {
  if (element_size_bytes_log2 < 2 || element_size_bytes_log2 > 4) {
    assert_unhandled_case(element_size_bytes_log2);
    return nullptr;
  }
  return uint_srvs_[element_size_bytes_log2 - 2].Get();
}

ID3D11UnorderedAccessView* D3D11SharedMemory::GetUintPow2UAV(
    uint32_t element_size_bytes_log2) const {
  if (element_size_bytes_log2 < 2 || element_size_bytes_log2 > 4) {
    assert_unhandled_case(element_size_bytes_log2);
    return nullptr;
  }
  return uint_uavs_[element_size_bytes_log2 - 2].Get();
}

bool D3D11SharedMemory::AllocateSparseHostGpuMemoryRange(uint32_t offset_allocations,
                                                         uint32_t length_allocations) {
  // The whole buffer is committed at creation.
  return true;
}

void D3D11SharedMemory::OnRangeRequested(uint32_t start, uint32_t length) {
  for (ResolvedRange& range : resolved_ranges_) {
    range.is_read |= start < range.end && start + length > range.start;
  }
}

void D3D11SharedMemory::OnResolved(uint32_t start, uint32_t length) {
  GpuTelemetry& telemetry = command_processor_.telemetry();
  if (!telemetry.IsRecording()) {
    return;
  }
  const uint32_t end = start + length;
  std::erase_if(resolved_ranges_, [&](const ResolvedRange& range) {
    if (range.start < start || range.end > end) {
      return false;
    }
    if (!range.is_read) {
      telemetry.Add(GpuTelemetry::kResolvesUnread);
    }
    return true;
  });
  constexpr size_t kMaxRangeCount = 64;
  if (resolved_ranges_.size() >= kMaxRangeCount) {
    resolved_ranges_.erase(resolved_ranges_.begin());
  }
  resolved_ranges_.push_back({start, end, false});
}

uint32_t D3D11SharedMemory::GetReadAheadPageCount(uint32_t page_end, uint32_t limit_page) {
  const auto profile = command_processor_.GetD3D11Provider().GetHardwareProfile();
  const uint64_t minimum_frame_bytes = ui::d3d11::ReadAheadThresholdBytes(profile);
  const uint64_t frame_bytes = command_processor_.telemetry().GetFrame(GpuTelemetry::kUploadBytes);
  const uint32_t block_bytes = adaptive_upload_
      ? ui::d3d11::AdaptiveReadAheadBlockBytes(profile, frame_bytes)
      : ui::d3d11::ReadAheadBlockBytes(profile);
  if (!is_read_ahead_enabled_ || memory_pressure_ || frame_bytes < minimum_frame_bytes) {
    return 0;
  }
  const uint32_t block_pages = block_bytes >> page_size_log2();
  const uint32_t total_pages = kBufferSize >> page_size_log2();
  limit_page = std::min(limit_page, total_pages);
  if (!block_pages || page_end >= limit_page) return 0;
  const uint32_t remaining = std::min((block_pages - page_end % block_pages) % block_pages,
                                      limit_page - page_end);
  uint32_t count = remaining ? GetInvalidPageCount(page_end, remaining) : 0;
#if REX_PLATFORM_WIN32
  // Nobody has said that the game has allocated these pages.
  uint32_t readable_count = 0;
  while (readable_count < count) {
    const uint8_t* address = static_cast<const uint8_t*>(
        memory().TranslatePhysical((page_end + readable_count) << page_size_log2()));
    MEMORY_BASIC_INFORMATION information;
    if (!VirtualQuery(address, &information, sizeof(information)) ||
        information.State != MEM_COMMIT || (information.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
      break;
    }
    const uint64_t region_bytes = information.RegionSize -
                                  size_t(address - static_cast<const uint8_t*>(information.BaseAddress));
    readable_count += uint32_t(std::min(region_bytes >> page_size_log2(), uint64_t(count - readable_count)));
    if (region_bytes < (uint64_t(1) << page_size_log2())) {
      break;
    }
  }
  count = std::min(count, readable_count);
#endif
  if (staged_upload_) {
    const uint64_t max_speculative = profile == ui::d3d11::HardwareProfile::kGF110
                                         ? (512u << 10) : (2u << 20);
    const uint64_t already = command_processor_.telemetry().GetFrame(GpuTelemetry::kUploadReadAheadBytes);
    const uint64_t remaining_bytes = max_speculative > already ? max_speculative - already : 0;
    count = uint32_t(std::min<uint64_t>(count, remaining_bytes >> page_size_log2()));
  }
  return count;
}

uint64_t D3D11SharedMemory::GetStagingBytes() const {
  return uint64_t(kStagingBytes) * (uint32_t(bool(staging_[0])) + uint32_t(bool(staging_[1])));
}

bool D3D11SharedMemory::TryStagedUpload(uint32_t start, uint32_t length) {
  if (!staged_upload_ || memory_pressure_ || length < (64u << 10) || length > kStagingBytes)
    return false;
  auto& slot = staging_[staging_next_++ % 2];
  if (!slot) {
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = kStagingBytes;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(command_processor_.GetDevice()->CreateBuffer(&desc, nullptr, &slot))) {
      staged_upload_ = false;
      return false;
    }
  }
  auto* context = command_processor_.GetContext();
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context->Map(slot.Get(), 0, D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
    command_processor_.telemetry().Add(GpuTelemetry::kStagingFallbacks);
    return false;
  }
  std::memcpy(mapped.pData, memory().TranslatePhysical(start), length);
  context->Unmap(slot.Get(), 0);
  const D3D11_BOX box = {0, 0, 0, length, 1, 1};
  context->CopySubresourceRegion(buffer_.Get(), 0, start, 0, 0, slot.Get(), 0, &box);
  command_processor_.telemetry().Add(GpuTelemetry::kStagedUploadBytes, length);
  return true;
}

bool D3D11SharedMemory::UploadRanges(
    const std::vector<std::pair<uint32_t, uint32_t>>& upload_page_ranges) {
  if (upload_page_ranges.empty()) {
    return true;
  }
  ID3D11DeviceContext* context = command_processor_.GetContext();
  GpuTelemetry::ScopedNanosecondTimer timer(command_processor_.telemetry(),
                                            GpuTelemetry::kUploadNanoseconds);
  command_processor_.telemetry().Add(GpuTelemetry::kUploads, upload_page_ranges.size());
  uint32_t page_size_log2_value = page_size_log2();
  for (size_t i = 0; i < upload_page_ranges.size(); ++i) {
    // V2.1 merges only exactly adjacent dirty ranges. Never upload across a
    // valid/GPU-written gap, even if doing so would reduce the call count.
    auto upload_range = upload_page_ranges[i];
    if (staged_upload_) {
      while (i + 1 < upload_page_ranges.size() &&
             upload_page_ranges[i + 1].first == upload_range.first + upload_range.second) {
        upload_range.second += upload_page_ranges[++i].second;
      }
    }
    uint32_t start = upload_range.first << page_size_log2_value;
    // Do not speculatively upload the next explicitly requested range twice.
    // Preserve original read-ahead policy on the historical presets.
    const uint32_t page_end = upload_range.first + upload_range.second;
    uint32_t limit_page = kBufferSize >> page_size_log2_value;
    if (adaptive_upload_ && i + 1 < upload_page_ranges.size() &&
        upload_page_ranges[i + 1].first >= upload_range.first) {
      limit_page = upload_page_ranges[i + 1].first;
    }
    const uint32_t read_ahead = GetReadAheadPageCount(page_end, limit_page);
    uint32_t length = (upload_range.second + read_ahead) << page_size_log2_value;
    MakeRangeValid(start, length, false);
    // UpdateSubresource copies the data before returning, and orders the copy
    // after the work already submitted to the context.
    D3D11_BOX box = {};
    box.left = start;
    box.right = start + length;
    box.top = 0;
    box.bottom = 1;
    box.front = 0;
    box.back = 1;
    command_processor_.telemetry().Add(GpuTelemetry::kUploadBytes, length);
    command_processor_.telemetry().Add(GpuTelemetry::kUploadReadAheadBytes,
                                      uint64_t(read_ahead) << page_size_log2_value);
    if (!TryStagedUpload(start, length))
      context->UpdateSubresource(buffer_.Get(), 0, &box, memory().TranslatePhysical(start), 0, 0);
  }
  return true;
}

}  // namespace rex::graphics::d3d11
