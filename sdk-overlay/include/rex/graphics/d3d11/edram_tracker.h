/**
 * @file        graphics/d3d11/edram_tracker.h
 * @brief       Where the latest contents of each EDRAM tile are, for avoiding copies.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace rex::graphics::d3d11 {

// The common RenderTargetCache decides which render target owns each EDRAM tile. That's the
// logical ownership. Copying the contents to the new owner immediately is always correct, but
// often useless: they may get cleared or overwritten, may never be read, or may be returned
// to the previous owner unchanged. This class remembers what would have to be copied, and
// requests the copy only when the contents are needed.
//
// For each tile of each target, and separately for the main aspect (color or depth) and the
// stencil, the host texture either has the contents (the source is kNone), or they have to be
// copied from another target (which may itself need them from yet another one), or filled with
// a known value (kFill).
//
// Invariants, for every tile:
// - Only the owner is written to by the guest.
// - A target other than the owner has a source only if the owner needs it, directly or not.
//   Everything else is discarded when the owner changes. So sources never form a cycle, and
//   writing to the owner never changes what something else still has to be copied from.
// - The known bits describe the guest contents, no matter whether the texture has them yet.
//
// No Direct3D here, and not thread-safe.
class EdramTracker {
 public:
  static constexpr uint32_t kTileCount = 2048;

  using Target = uint16_t;
  static constexpr Target kNone = 0;
  static constexpr Target kFill = UINT16_MAX;

  // Color or depth, and stencil.
  static constexpr uint8_t kMain = 1;
  static constexpr uint8_t kStencil = 2;

  struct Options {
    // Don't copy what's going to be cleared.
    bool clear = false;
    // Don't copy what a draw is proven to replace.
    bool overwrite = false;
    // Copy when the contents are needed, not when the owner changes.
    bool lazy = false;
    // Copy depth and stencil independently.
    bool stencil = false;
    // Replace copies of known values, and of the known stencil bits, with fills.
    bool known = false;
    // Copy the rest at once if a target needs its contents piece by piece.
    bool batching = false;

    bool Any() const { return clear || overwrite || lazy || stencil || known || batching; }
  };

  struct TargetInfo {
    // In tiles of the target's own size of a pixel.
    uint32_t base_tiles = 0;
    uint32_t pitch_tiles = 1;
    uint32_t tile_width_pixels = 80;
    uint32_t tile_height_pixels = 16;
    bool is_depth = false;
    bool is_64bpp = false;
    // The host depth has more precision than the guest contents. The depth of these is
    // copied by the caller when the owner changes.
    bool is_depth_eager = false;
  };

  // In guest pixels, the end is exclusive.
  struct Rectangle {
    uint32_t left = 0, top = 0, right = 0, bottom = 0;
    bool IsEmpty() const { return left >= right || top >= bottom; }
    bool Contains(const Rectangle& other) const {
      return other.left >= left && other.top >= top && other.right <= right &&
             other.bottom <= bottom;
    }
  };

  // Consecutive tiles with the same source.
  struct Run {
    uint32_t start_tiles = 0;
    uint32_t end_tiles = 0;
    // kFill for fills.
    Target source = kNone;
    uint8_t aspects = 0;
    // Stencil bits not needing to be copied, as their value is known.
    uint8_t stencil_known_bits = 0;
    // The whole value for fills, the known stencil bits for copies.
    uint32_t value = 0;
  };

  class Executor {
   public:
    virtual ~Executor() = default;
    // The sources have valid contents.
    virtual void CopyTiles(Target dest, const std::vector<Run>& runs) = 0;
    virtual void FillTiles(Target dest, const std::vector<Run>& runs) = 0;
  };

  // How the stencil can be changed by a draw.
  struct StencilWrite {
    uint8_t write_mask = 0;
    // Bits that may be inverted, incremented and so on.
    bool may_set_any = false;
    bool may_zero = false;
    uint8_t replace_count = 0;
    std::array<uint8_t, 2> replace_values{};
  };

  struct Draw {
    // Nothing outside is changed or read.
    Rectangle touched;
    // Every sample inside is covered, may be empty.
    Rectangle covered;
    // What's read or written.
    uint8_t aspects = 0;
    uint8_t written = 0;
    // What's replaced without depending on the previous contents where covered.
    uint8_t overwritten = 0;
    StencilWrite stencil;
    // If the stencil is overwritten, with what.
    uint8_t stencil_value = 0;
  };

  struct Statistics {
    // In tiles of one aspect.
    uint64_t requested_tiles = 0;
    uint64_t copied_tiles = 0;
    uint64_t copied_main_tiles = 0;
    uint64_t copied_stencil_tiles = 0;
    uint64_t filled_tiles = 0;
    // The contents were already there.
    uint64_t returned_tiles = 0;
    uint64_t cleared_tiles = 0;
    uint64_t overwritten_tiles = 0;
    // Never needed by anything.
    uint64_t dead_tiles = 0;
    uint64_t deferred_tiles = 0;
    uint64_t pending_tiles = 0;
    uint64_t peak_pending_tiles = 0;
    uint64_t materializations = 0;
  };

  EdramTracker(const Options& options, Executor& executor);

  const Options& options() const { return options_; }
  const Statistics& statistics() const { return statistics_; }

  Target AddTarget(const TargetInfo& info);
  // Must not be referenced.
  void RemoveTarget(Target target);
  // Whether the target owns anything, or something still has to be copied from it.
  bool IsReferenced(Target target) const;

  Target owner(uint32_t tile) const { return owners_[tile]; }

  // Changes the owner of the range. For targets with is_depth_eager, copying the depth from
  // the previous owners, which become valid, is up to the caller.
  void SetOwner(Target dest, uint32_t start_tiles, uint32_t end_tiles);

  // Whether PrepareDraw may have anything to do, and whether it depends on the coverage.
  bool NeedsPrepareDraw(Target target, const Rectangle& touched, uint8_t aspects,
                        uint8_t written, bool& is_coverage_useful_out) const;
  // Before a draw. Makes everything valid that it may read, or may preserve.
  void PrepareDraw(Target target, const Draw& draw);
  // Returns true if the clear was deferred, false if the caller has to do it.
  bool Clear(Target target, const Rectangle& rectangle, uint32_t value, bool is_value_uniform);
  // For the owners of the tiles, before reading them. In rows from the base, wrapping.
  void PrepareRead(uint32_t base_tiles, uint32_t row_length_tiles, uint32_t rows,
                   uint32_t pitch_tiles);
  void MaterializeAll(Target target);

  // Whether nothing in the texture of the target is needed other than what will be filled.
  bool CanFillWhole(Target target, const std::vector<Run>& runs) const;

  // For tests.
  Target GetSource(Target target, uint32_t tile, uint8_t aspect) const {
    return targets_[target]->sources[aspect == kStencil][tile];
  }
  uint32_t GetKnownBits(Target target, uint32_t tile) const {
    return targets_[target]->known_bits[tile];
  }
  uint32_t GetKnownValue(Target target, uint32_t tile) const {
    return targets_[target]->known_values[tile];
  }

 private:
  struct TileSet {
    std::array<uint64_t, kTileCount / 64> bits{};
    void Set(uint32_t tile) { bits[tile >> 6] |= uint64_t(1) << (tile & 63); }
    bool Get(uint32_t tile) const { return (bits[tile >> 6] >> (tile & 63)) & 1; }
    bool IsEmpty() const {
      for (uint64_t word : bits) {
        if (word) {
          return false;
        }
      }
      return true;
    }
    template <typename F>
    void ForEach(F&& function) const {
      for (uint32_t i = 0; i < bits.size(); ++i) {
        for (uint64_t word = bits[i]; word; word &= word - 1) {
          function(i * 64 + uint32_t(std::countr_zero(word)));
        }
      }
    }
  };

  struct TargetState {
    TargetInfo info;
    // Main, stencil.
    std::array<std::array<Target, kTileCount>, 2> sources{};
    std::array<uint32_t, 2> pending_counts{};
    // Bits of the guest value that are the same in all samples of the tile, and the values.
    std::array<uint32_t, kTileCount> known_bits{};
    std::array<uint32_t, kTileCount> known_values{};
    // What doesn't need anything to be done until something else happens to the target.
    bool is_prepared = false;
    Rectangle prepared_rectangle;
    uint8_t prepared_aspects = 0;
    uint8_t prepared_written = 0;
    uint8_t prepared_stencil_mask = 0;
    // Since the owner of something was changed to this.
    uint32_t materialization_count = 0;

    bool HasPending() const { return pending_counts[0] || pending_counts[1]; }
  };

  // Inclusive of the beginning, exclusive of the end.
  struct TileRectangle {
    uint32_t left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(uint32_t x, uint32_t y) const {
      return x >= left && x < right && y >= top && y < bottom;
    }
  };
  static TileRectangle GetTouchedTiles(const TargetInfo& info, const Rectangle& rectangle);
  static TileRectangle GetCoveredTiles(const TargetInfo& info, const Rectangle& rectangle);
  template <typename F>
  static void ForEachTile(const TargetInfo& info, const TileRectangle& rectangle, F&& function);

  // Bits of the 32-bit guest value.
  static uint32_t GetAspectBits(const TargetInfo& info, uint8_t aspect) {
    return info.is_depth ? (aspect == kStencil ? 0xFF : 0xFFFFFF00) : UINT32_MAX;
  }
  // Which aspects of the source the aspect of the destination consists of.
  static uint8_t GetNeededAspects(const TargetInfo& dest, uint8_t aspect,
                                  const TargetInfo& source) {
    if (!source.is_depth) {
      return kMain;
    }
    return dest.is_depth ? aspect : uint8_t(kMain | kStencil);
  }

  void SetSource(TargetState& target, uint32_t tile, uint32_t aspect_index, Target source);
  // Following the sources that have to get their contents from elsewhere themselves. May be
  // the destination itself.
  Target FindSource(Target dest, uint8_t aspect, Target source, uint32_t tile) const;
  uint8_t GetAspectsNeededByOwner(Target target, uint32_t tile) const;
  void Materialize(Target target, const TileSet& main, const TileSet& stencil);

  Options options_;
  Executor& executor_;
  Statistics statistics_;
  std::array<Target, kTileCount> owners_{};
  // [0] is always null.
  std::vector<std::unique_ptr<TargetState>> targets_;
};

}  // namespace rex::graphics::d3d11
