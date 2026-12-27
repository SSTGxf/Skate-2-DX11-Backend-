/**
 * @file        graphics/d3d11/scaled_resolve_memory.h
 * @brief       Resolution-scaled copies of resolved guest memory.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include <rex/ui/d3d11/d3d11_api.h>

namespace rex::graphics::d3d11 {

// With draw resolution scaling, resolves write the scaled image to memory where
// guest address A is at A * scale_x * scale_y. That address space is up to
// 8 GB, which on Direct3D 12 is backed by tiled resources. Those are optional in
// Direct3D 11, and not available on Fermi. Instead, buffers are created for the
// ranges that are actually used, usually one for each resolved texture. If a
// range is requested that no single buffer covers, the buffers it overlaps are
// replaced with one covering all of them, on the GPU.
class ScaledResolveMemory {
 public:
  ScaledResolveMemory(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t scale_x,
                      uint32_t scale_y)
      : device_(device), context_(context), scale_area_(scale_x * scale_y) {}

  // R32_UINT, R32G32_UINT or R32G32B32A32_UINT views starting at the scaled
  // start address. Valid until the next Get call. nullptr on failure.
  ID3D11UnorderedAccessView* GetUAV(uint32_t start_unscaled, uint32_t length_unscaled,
                                    uint32_t element_size_log2);
  ID3D11ShaderResourceView* GetSRV(uint32_t start_unscaled, uint32_t length_unscaled,
                                   uint32_t element_size_log2);

  // Creates the memory for the range if needed.
  bool Ensure(uint32_t start_unscaled, uint32_t length_unscaled) {
    return !length_unscaled || RequestRange(start_unscaled, length_unscaled) != buffers_.end();
  }

  // ByteAddressBuffer. The start address must be 4 KB-aligned.
  ID3D11ShaderResourceView* GetRawSRV(uint32_t start_unscaled, uint32_t length_unscaled) {
    return GetSRV(start_unscaled, length_unscaled, kElementSizeLog2Raw);
  }

  void Clear();

  uint64_t allocated_bytes() const { return allocated_bytes_; }
  size_t buffer_count() const { return buffers_.size(); }
  uint64_t merge_count() const { return merge_count_; }

 private:
  // Granularity of the unscaled ranges.
  static constexpr uint32_t kPageSizeLog2 = 16;
  static constexpr uint32_t kElementSizeLog2Raw = 0;
  static constexpr uint32_t kMemorySize = 512 * 1024 * 1024;

  struct View {
    uint32_t start_unscaled;
    uint32_t length_unscaled;
    uint32_t element_size_log2;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  };
  struct Buffer {
    uint32_t end_unscaled = 0;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    std::vector<View> views;
  };

  // The key is the unscaled start address. The ranges don't overlap.
  using BufferMap = std::map<uint32_t, Buffer>;

  BufferMap::iterator RequestRange(uint32_t start_unscaled, uint32_t length_unscaled);
  View* RequestView(uint32_t start_unscaled, uint32_t length_unscaled, uint32_t element_size_log2);

  ID3D11Device* device_;
  ID3D11DeviceContext* context_;
  uint32_t scale_area_;
  BufferMap buffers_;
  uint64_t allocated_bytes_ = 0;
  uint64_t merge_count_ = 0;
};

}  // namespace rex::graphics::d3d11
