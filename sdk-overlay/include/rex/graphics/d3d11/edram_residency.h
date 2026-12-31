// Copyright: see LICENSE. BSD 3-Clause License.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace rex::graphics::d3d11 {

// CPU metadata for the existing 10 MiB GPU EDRAM buffer. Only 32-bit tile dumps
// are cached: a hit requires the same live source and column layout, and no
// intervening potential write. The GPU buffer, not this metadata, holds data.
class EdramResidency {
 public:
  static constexpr uint32_t kTileCount = 2048;
  struct Rect {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    bool Empty() const { return !width || !height; }
  };

  void Reset() { valid_groups_ = 0; valid_.fill(0); }
  bool Empty() const { return !valid_groups_; }
  void ForgetSource(const void* source) {
    for (uint32_t tile = 0; tile < kTileCount && !Empty(); ++tile)
      if (entries_[tile].source == source) Invalidate(tile, 1);
  }

  // Invalidate any cached tile in a contiguous, possibly wrapping range.
  void Invalidate(uint32_t start, uint32_t count) {
    if (Empty() || !count) return;
    if (count >= kTileCount) { Reset(); return; }
    while (count) {
      const uint32_t tile = start & (kTileCount - 1);
      const uint32_t group = tile >> 6, bit = tile & 63;
      const uint32_t length = std::min(count, 64u - bit);
      const uint64_t mask = (UINT64_MAX >> (64 - length)) << bit;
      valid_[group] &= ~mask;
      if (!valid_[group]) valid_groups_ &= ~(uint32_t(1) << group);
      start += length;
      count -= length;
    }
  }

  // Conservative scissor/clear coverage in guest pixels. Clamp to one EDRAM
  // address space of rows and use the same wrapping as the tracker.
  void InvalidatePixels(uint32_t base, uint32_t pitch, uint32_t tile_width,
                        uint32_t tile_height, uint32_t left, uint32_t top,
                        uint32_t right, uint32_t bottom) {
    if (Empty() || left >= right || top >= bottom) return;
    if (!pitch || !tile_width || !tile_height) { Reset(); return; }
    const uint32_t x0 = left / tile_width;
    const uint32_t x1 = std::min((right - 1) / tile_width + 1, pitch);
    if (x0 >= x1) return;
    const uint32_t y1 = std::min((bottom - 1) / tile_height + 1,
                                 (kTileCount - 1) / pitch + 1);
    for (uint32_t y = top / tile_height; y < y1 && !Empty(); ++y) {
      const uint32_t row = y * pitch;
      if (row + x0 >= kTileCount) break;
      Invalidate(base + row + x0, std::min(x1 - x0, kTileCount - row - x0));
    }
  }

  bool Matches(uint32_t address, const void* source, bool swapped) const {
    const uint32_t tile = address & (kTileCount - 1);
    return (valid_[tile >> 6] & (uint64_t(1) << (tile & 63))) &&
           entries_[tile].source == source && entries_[tile].swapped == swapped;
  }

  // One bounding rectangle (rather than one dispatch per dirty run) keeps the
  // driver overhead bounded by the original number of dispatches.
  Rect DirtyBounds(uint32_t start, uint32_t pitch, uint32_t width, uint32_t height,
                   const void* source, bool swapped) const {
    if (Empty()) return {0, 0, width, height};
    uint32_t min_x = width, min_y = height, max_x = 0, max_y = 0;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        if (!Matches(start + y * pitch + x, source, swapped)) {
          min_x = std::min(min_x, x); min_y = std::min(min_y, y);
          max_x = std::max(max_x, x + 1); max_y = std::max(max_y, y + 1);
        }
      }
    }
    if (!max_x) return {};
    return {min_x, min_y, max_x - min_x, max_y - min_y};
  }

  // Called only after the corresponding GPU dispatch has been submitted.
  void Mark(uint32_t start, uint32_t pitch, uint32_t width, uint32_t height,
            const void* source, bool swapped) {
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const uint32_t tile = (start + y * pitch + x) & (kTileCount - 1);
        const uint32_t group = tile >> 6;
        entries_[tile] = {source, swapped};
        valid_[group] |= uint64_t(1) << (tile & 63);
        valid_groups_ |= uint32_t(1) << group;
      }
    }
  }

 private:
  struct Entry { const void* source = nullptr; bool swapped = false; };
  std::array<Entry, kTileCount> entries_{};
  std::array<uint64_t, kTileCount / 64> valid_{};
  uint32_t valid_groups_ = 0;
};

}  // namespace rex::graphics::d3d11
