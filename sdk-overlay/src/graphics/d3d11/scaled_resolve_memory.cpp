/**
 * @file        graphics/d3d11/scaled_resolve_memory.cpp
 * @brief       Resolution-scaled copies of resolved guest memory.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/graphics/d3d11/scaled_resolve_memory.h>

#include <algorithm>
#include <iterator>

#include <rex/assert.h>
#include <rex/logging.h>
#include <rex/math.h>

namespace rex::graphics::d3d11 {

namespace {

DXGI_FORMAT GetUintFormat(uint32_t element_size_log2) {
  switch (element_size_log2) {
    case 2:
      return DXGI_FORMAT_R32_UINT;
    case 3:
      return DXGI_FORMAT_R32G32_UINT;
    case 4:
      return DXGI_FORMAT_R32G32B32A32_UINT;
    default:
      return DXGI_FORMAT_UNKNOWN;
  }
}

}  // namespace

void ScaledResolveMemory::Clear() {
  buffers_.clear();
  allocated_bytes_ = 0;
}

ScaledResolveMemory::BufferMap::iterator ScaledResolveMemory::RequestRange(
    uint32_t start_unscaled, uint32_t length_unscaled) {
  if (!length_unscaled || start_unscaled >= kMemorySize ||
      kMemorySize - start_unscaled < length_unscaled) {
    return buffers_.end();
  }
  uint32_t start = start_unscaled & ~((UINT32_C(1) << kPageSizeLog2) - 1);
  uint32_t end = rex::align(start_unscaled + length_unscaled, UINT32_C(1) << kPageSizeLog2);

  // The first buffer ending after the start of the range.
  auto first = buffers_.upper_bound(start);
  if (first != buffers_.begin()) {
    auto previous = std::prev(first);
    if (previous->second.end_unscaled > start) {
      if (previous->second.end_unscaled >= end) {
        return previous;
      }
      first = previous;
    }
  }
  // The buffer after the last overlapping one.
  auto last = first;
  uint32_t new_start = start, new_end = end;
  while (last != buffers_.end() && last->first < end) {
    new_start = std::min(new_start, last->first);
    new_end = std::max(new_end, last->second.end_unscaled);
    ++last;
  }

  uint64_t size = uint64_t(new_end - new_start) * scale_area_;
  if (size > UINT32_MAX) {
    REXGPU_ERROR("Direct3D 11 scaled resolve memory: a range of {} MB is too large", size >> 20);
    return buffers_.end();
  }
  Buffer new_buffer;
  new_buffer.end_unscaled = new_end;
  D3D11_BUFFER_DESC desc = {};
  desc.ByteWidth = UINT(size);
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
  desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
  if (FAILED(device_->CreateBuffer(&desc, nullptr, &new_buffer.buffer))) {
    REXGPU_ERROR("Direct3D 11 scaled resolve memory: failed to create a {} MB buffer", size >> 20);
    return buffers_.end();
  }
  // Not everything in the range may be written before being read.
  D3D11_UNORDERED_ACCESS_VIEW_DESC clear_uav_desc = {};
  clear_uav_desc.Format = DXGI_FORMAT_R32G32B32A32_UINT;
  clear_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
  clear_uav_desc.Buffer.NumElements = UINT(size >> 4);
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> clear_uav;
  if (SUCCEEDED(
          device_->CreateUnorderedAccessView(new_buffer.buffer.Get(), &clear_uav_desc, &clear_uav))) {
    static const UINT kZero[4] = {};
    context_->ClearUnorderedAccessViewUint(clear_uav.Get(), kZero);
  }
  for (auto it = first; it != last; ++it) {
    context_->CopySubresourceRegion(new_buffer.buffer.Get(), 0,
                                    UINT(uint64_t(it->first - new_start) * scale_area_), 0, 0,
                                    it->second.buffer.Get(), 0, nullptr);
    allocated_bytes_ -= uint64_t(it->second.end_unscaled - it->first) * scale_area_;
    ++merge_count_;
  }
  buffers_.erase(first, last);
  allocated_bytes_ += size;
  return buffers_.emplace(new_start, std::move(new_buffer)).first;
}

ScaledResolveMemory::View* ScaledResolveMemory::RequestView(uint32_t start_unscaled,
                                                            uint32_t length_unscaled,
                                                            uint32_t element_size_log2) {
  bool is_raw = element_size_log2 == kElementSizeLog2Raw;
  if (!is_raw && GetUintFormat(element_size_log2) == DXGI_FORMAT_UNKNOWN) {
    assert_unhandled_case(element_size_log2);
    return nullptr;
  }
  auto it = RequestRange(start_unscaled, length_unscaled);
  if (it == buffers_.end()) {
    return nullptr;
  }
  std::vector<View>& views = it->second.views;
  for (View& view : views) {
    if (view.start_unscaled == start_unscaled && view.length_unscaled == length_unscaled &&
        view.element_size_log2 == element_size_log2) {
      return &view;
    }
  }
  constexpr size_t kMaxViewsPerBuffer = 64;
  if (views.size() >= kMaxViewsPerBuffer) {
    views.clear();
  }
  View& view = views.emplace_back();
  view.start_unscaled = start_unscaled;
  view.length_unscaled = length_unscaled;
  view.element_size_log2 = element_size_log2;
  if (is_raw) {
    element_size_log2 = 2;
  }
  UINT first_element =
      UINT((uint64_t(start_unscaled - it->first) * scale_area_) >> element_size_log2);
  // Up to the end of the element containing the end.
  UINT element_count =
      UINT((uint64_t(length_unscaled) * scale_area_ + ((UINT64_C(1) << element_size_log2) - 1)) >>
           element_size_log2);
  element_count = std::min(
      element_count,
      UINT((uint64_t(it->second.end_unscaled - it->first) * scale_area_) >> element_size_log2) -
          first_element);
  if (is_raw) {
    D3D11_SHADER_RESOURCE_VIEW_DESC raw_srv_desc = {};
    raw_srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    raw_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    raw_srv_desc.BufferEx.FirstElement = first_element;
    raw_srv_desc.BufferEx.NumElements = element_count;
    raw_srv_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    if (FAILED(device_->CreateShaderResourceView(it->second.buffer.Get(), &raw_srv_desc,
                                                 &view.srv))) {
      REXGPU_ERROR("Direct3D 11 scaled resolve memory: failed to create a raw view");
      views.pop_back();
      return nullptr;
    }
    return &view;
  }
  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
  uav_desc.Format = GetUintFormat(element_size_log2);
  uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
  uav_desc.Buffer.FirstElement = first_element;
  uav_desc.Buffer.NumElements = element_count;
  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv_desc.Format = uav_desc.Format;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
  srv_desc.Buffer.FirstElement = first_element;
  srv_desc.Buffer.NumElements = element_count;
  if (FAILED(device_->CreateUnorderedAccessView(it->second.buffer.Get(), &uav_desc, &view.uav)) ||
      FAILED(device_->CreateShaderResourceView(it->second.buffer.Get(), &srv_desc, &view.srv))) {
    REXGPU_ERROR("Direct3D 11 scaled resolve memory: failed to create views");
    views.pop_back();
    return nullptr;
  }
  return &view;
}

ID3D11UnorderedAccessView* ScaledResolveMemory::GetUAV(uint32_t start_unscaled,
                                                       uint32_t length_unscaled,
                                                       uint32_t element_size_log2) {
  View* view = RequestView(start_unscaled, length_unscaled, element_size_log2);
  return view ? view->uav.Get() : nullptr;
}

ID3D11ShaderResourceView* ScaledResolveMemory::GetSRV(uint32_t start_unscaled,
                                                      uint32_t length_unscaled,
                                                      uint32_t element_size_log2) {
  View* view = RequestView(start_unscaled, length_unscaled, element_size_log2);
  return view ? view->srv.Get() : nullptr;
}

}  // namespace rex::graphics::d3d11
