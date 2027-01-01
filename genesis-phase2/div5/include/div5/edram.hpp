#pragma once
// Skate (Xbox 360 guest) EDRAM model: dirty-tile tracking, residency budget,
// and per-frame resolve planning.
//
// This is an offline model. It does not launch Skate, touch a GPU, or claim
// any guest frame rate. The 10 MiB default is the Xbox 360 EDRAM capacity;
// every other number a caller supplies is a budget/target, not a result.
#include <cstdint>
#include <string>
#include <vector>

namespace div5::edram {

inline constexpr std::uint64_t kXbox360EdramBytes = 10ull * 1024 * 1024;

struct TileCoord {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    bool operator==(const TileCoord& o) const { return x == o.x && y == o.y; }
};

enum class SurfaceKind { Color, Depth, MsaaColor, ResolveTarget };

struct SurfaceDesc {
    std::string name;
    SurfaceKind kind = SurfaceKind::Color;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t bytes_per_pixel = 4;
    std::uint32_t samples = 1;   // MSAA sample count stored in EDRAM.
    bool pinned = false;         // Pinned surfaces are never evicted.
    int priority = 0;            // Higher survives eviction longer.

    // 0 on invalid/overflowing geometry.
    std::uint64_t bytes() const;
};

// Fixed-capacity residency accounting. Admission is all-or-nothing: a surface
// either fits whole or is rejected/evicts lower-priority residents; partial
// residency is never silently assumed.
class ResidencyBudget {
public:
    explicit ResidencyBudget(std::uint64_t capacity_bytes = kXbox360EdramBytes);

    // Admit only if it fits in current free space.
    bool admit(const SurfaceDesc& desc, std::string* error = nullptr);
    // Admit, evicting lowest-priority (then oldest) non-pinned residents until
    // it fits. Evicted names are reported in eviction order. On failure the
    // budget is left unchanged (no speculative eviction).
    bool admit_with_eviction(const SurfaceDesc& desc,
                             std::vector<std::string>* evicted = nullptr,
                             std::string* error = nullptr);
    bool release(const std::string& name);
    bool contains(const std::string& name) const;

    std::uint64_t capacity() const { return capacity_; }
    std::uint64_t used() const { return used_; }
    std::uint64_t free_bytes() const { return capacity_ - used_; }
    std::uint64_t peak_used() const { return peak_used_; }
    std::size_t resident_count() const { return residents_.size(); }

private:
    struct Resident {
        SurfaceDesc desc;
        std::uint64_t bytes = 0;
        std::uint64_t admitted_seq = 0;
    };
    std::uint64_t capacity_;
    std::uint64_t used_ = 0;
    std::uint64_t peak_used_ = 0;
    std::uint64_t next_seq_ = 1;
    std::vector<Resident> residents_;
};

struct DirtyTile {
    TileCoord coord;
    int priority = 0;            // Higher resolves first.
    std::uint64_t sequence = 0;  // First-dirtied order within the frame.
};

// Tracks which framebuffer tiles were written since the last resolve.
// Rectangles are clipped to the surface; re-dirtying a tile keeps the
// highest priority seen and the earliest sequence.
class DirtyTileTracker {
public:
    DirtyTileTracker(std::uint32_t width, std::uint32_t height,
                     std::uint32_t tile_width = 128,
                     std::uint32_t tile_height = 128);

    std::uint32_t tiles_x() const { return tiles_x_; }
    std::uint32_t tiles_y() const { return tiles_y_; }
    std::size_t tile_count() const {
        return static_cast<std::size_t>(tiles_x_) * tiles_y_;
    }

    void mark_tile(std::uint32_t tx, std::uint32_t ty, int priority = 0);
    // Pixel-space rectangle; clipped, empty/off-surface rects are no-ops.
    void mark_rect(std::int64_t x, std::int64_t y, std::int64_t w,
                   std::int64_t h, int priority = 0);
    void mark_all(int priority = 0);
    void clear();

    std::size_t dirty_count() const { return dirty_.size(); }
    bool is_dirty(std::uint32_t tx, std::uint32_t ty) const;
    // Bytes a full resolve of the dirty set would move at this format.
    std::uint64_t dirty_bytes(std::uint32_t bytes_per_pixel,
                              std::uint32_t samples = 1) const;
    std::uint64_t tile_bytes(std::uint32_t bytes_per_pixel,
                             std::uint32_t samples = 1) const;
    // Dirty tiles in resolve order: priority desc, then first-dirtied.
    std::vector<DirtyTile> ordered() const;

private:
    std::uint32_t width_, height_, tile_w_, tile_h_, tiles_x_, tiles_y_;
    std::vector<DirtyTile> dirty_;
    std::uint64_t next_seq_ = 1;
};

struct ResolvePlan {
    std::vector<std::vector<TileCoord>> batches;
    std::vector<TileCoord> deferred;  // Over this frame's budget; next frame.
    std::uint64_t bytes_planned = 0;
    std::uint64_t bytes_deferred = 0;
    std::size_t oversize_batches = 0;  // Single tile larger than the budget.
};

// Greedy priority-order resolve planning under a per-frame byte budget.
// A single tile larger than the whole budget is still scheduled alone
// (counted in oversize_batches) so planning can never deadlock; everything
// else that does not fit is deferred, never dropped.
ResolvePlan plan_resolves(const DirtyTileTracker& tracker,
                          std::uint64_t bytes_per_tile,
                          std::uint64_t budget_bytes_per_frame,
                          std::size_t max_tiles_per_batch = 64);

}  // namespace div5::edram
