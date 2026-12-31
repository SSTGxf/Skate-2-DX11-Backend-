/**
 * @file        graphics/d3d11/shared_memory.h
 * @brief       Direct3D 11 guest physical memory mirror.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Derived from the Direct3D 11 backend of ShiftGlue, which is based on the
 *              Direct3D 12 backend of Xenia, Copyright 2022 Ben Vanik (BSD license).
 */

#pragma once

#include <utility>
#include <vector>

#include <rex/graphics/shared_memory.h>
#include <rex/memory.h>
#include <rex/ui/d3d11/d3d11_api.h>

namespace rex::graphics::d3d11 {

class D3D11CommandProcessor;

// The 512 MB guest physical memory as one ordinary DEFAULT buffer (feature
// level 11_0 has no tiled resources). Guest CPU writes are uploaded with
// UpdateSubresource as the base class requests page ranges; resolves write it
// on the GPU through the raw or typed UAVs, so it is the only up-to-date copy
// of resolve output, which texture loads and vertex fetch read.
//
// D3D11 hazard tracking: binding the buffer as a UAV unbinds its SRVs and the
// index buffer, and the debug layer warns. Users that bind a UAV of it must
// unbind it after their dispatch or draw (D3D11CommandProcessor helpers).
class D3D11SharedMemory : public SharedMemory {
 public:
  using SharedMemory::IsRangeGpuWritten;
  using SharedMemory::IsWholeRangeGpuWritten;

  D3D11SharedMemory(D3D11CommandProcessor& command_processor, memory::Memory& memory);
  ~D3D11SharedMemory() override;

  bool Initialize();
  void Shutdown(bool from_destructor = false);

  // When a lot is uploaded in a frame, such as when a level has been loaded, whether to also
  // upload what's next to the requested pages. Most of the time of small uploads is for
  // protecting the pages, not for copying.
  void SetReadAheadEnabled(bool enabled) { is_read_ahead_enabled_ = enabled; }
  void SetStagedUploadEnabled(bool enabled) { staged_upload_ = enabled; }
  void SetMemoryPressure(bool pressure) { memory_pressure_ = pressure; }
  uint64_t GetStagingBytes() const;
  void SetAdaptiveUploadEnabled(bool enabled) { adaptive_upload_ = enabled; }

  // For knowing how many resolves are overwritten by other ones without having been read, only
  // for the statistics. Call after requesting the range for the resolve itself.
  void OnResolved(uint32_t start, uint32_t length);

  ID3D11Buffer* GetBuffer() const { return buffer_.Get(); }

  // ByteAddressBuffer / RWByteAddressBuffer views of the whole buffer.
  ID3D11ShaderResourceView* GetRawSRV() const { return raw_srv_.Get(); }
  ID3D11UnorderedAccessView* GetRawUAV() const { return raw_uav_.Get(); }
  // R32_UINT, R32G32_UINT or R32G32B32A32_UINT views for element size log2 2,
  // 3 or 4 (the smallest typed elements are 32-bit because of the 2^27 element
  // limit).
  ID3D11ShaderResourceView* GetUintPow2SRV(uint32_t element_size_bytes_log2) const;
  ID3D11UnorderedAccessView* GetUintPow2UAV(uint32_t element_size_bytes_log2) const;

 protected:
  bool AllocateSparseHostGpuMemoryRange(uint32_t offset_allocations,
                                        uint32_t length_allocations) override;
  void OnRangeRequested(uint32_t start, uint32_t length) override;
  bool UploadRanges(const std::vector<std::pair<uint32_t, uint32_t>>& upload_page_ranges) override;

 private:
  // Pages after the range that can be uploaded with it.
  uint32_t GetReadAheadPageCount(uint32_t page_end, uint32_t limit_page);

  D3D11CommandProcessor& command_processor_;
  bool is_read_ahead_enabled_ = false;
  bool adaptive_upload_ = false;
  bool staged_upload_ = false;
  bool memory_pressure_ = false;
  static constexpr uint32_t kStagingBytes = 1u << 20;
  Microsoft::WRL::ComPtr<ID3D11Buffer> staging_[2];
  uint32_t staging_next_ = 0;
  bool TryStagedUpload(uint32_t start, uint32_t length);
  struct ResolvedRange {
    uint32_t start;
    uint32_t end;
    bool is_read;
  };
  std::vector<ResolvedRange> resolved_ranges_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> raw_srv_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> raw_uav_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> uint_srvs_[3];
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uint_uavs_[3];
};

}  // namespace rex::graphics::d3d11
