#include "div5/edram.hpp"

#include <algorithm>
#include <limits>

namespace div5::edram {

std::uint64_t SurfaceDesc::bytes() const {
    if (width == 0 || height == 0 || bytes_per_pixel == 0 || samples == 0)
        return 0;
    std::uint64_t b = width;
    for (std::uint64_t f : {static_cast<std::uint64_t>(height),
                            static_cast<std::uint64_t>(bytes_per_pixel),
                            static_cast<std::uint64_t>(samples)}) {
        if (b > std::numeric_limits<std::uint64_t>::max() / f) return 0;
        b *= f;
    }
    return b;
}

ResidencyBudget::ResidencyBudget(std::uint64_t capacity_bytes)
    : capacity_(capacity_bytes) {}

bool ResidencyBudget::contains(const std::string& name) const {
    return std::any_of(residents_.begin(), residents_.end(),
                       [&](const Resident& r) { return r.desc.name == name; });
}

bool ResidencyBudget::admit(const SurfaceDesc& desc, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    std::uint64_t bytes = desc.bytes();
    if (desc.name.empty()) return fail("empty_name");
    if (bytes == 0) return fail("invalid_geometry");
    if (contains(desc.name)) return fail("already_resident");
    if (bytes > capacity_) return fail("exceeds_capacity");
    if (bytes > free_bytes()) return fail("insufficient_free");
    residents_.push_back(Resident{desc, bytes, next_seq_++});
    used_ += bytes;
    peak_used_ = std::max(peak_used_, used_);
    return true;
}

bool ResidencyBudget::admit_with_eviction(const SurfaceDesc& desc,
                                          std::vector<std::string>* evicted,
                                          std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    std::uint64_t bytes = desc.bytes();
    if (desc.name.empty()) return fail("empty_name");
    if (bytes == 0) return fail("invalid_geometry");
    if (contains(desc.name)) return fail("already_resident");
    if (bytes > capacity_) return fail("exceeds_capacity");

    // Plan evictions first; only mutate if the plan actually makes room.
    std::vector<const Resident*> candidates;
    for (const auto& r : residents_)
        if (!r.desc.pinned) candidates.push_back(&r);
    std::sort(candidates.begin(), candidates.end(),
              [](const Resident* a, const Resident* b) {
                  if (a->desc.priority != b->desc.priority)
                      return a->desc.priority < b->desc.priority;
                  return a->admitted_seq < b->admitted_seq;
              });
    std::uint64_t freed = free_bytes();
    std::vector<std::string> plan;
    for (const Resident* c : candidates) {
        if (freed >= bytes) break;
        // Never evict something at least as important as the newcomer.
        if (c->desc.priority >= desc.priority) break;
        plan.push_back(c->desc.name);
        freed += c->bytes;
    }
    if (freed < bytes) return fail("insufficient_free_after_eviction");
    for (const auto& name : plan) release(name);
    if (evicted) *evicted = plan;
    return admit(desc, error);
}

bool ResidencyBudget::release(const std::string& name) {
    auto it = std::find_if(residents_.begin(), residents_.end(),
                           [&](const Resident& r) { return r.desc.name == name; });
    if (it == residents_.end()) return false;
    used_ -= it->bytes;
    residents_.erase(it);
    return true;
}

DirtyTileTracker::DirtyTileTracker(std::uint32_t width, std::uint32_t height,
                                   std::uint32_t tile_width,
                                   std::uint32_t tile_height)
    : width_(width), height_(height),
      tile_w_(tile_width ? tile_width : 1),
      tile_h_(tile_height ? tile_height : 1),
      tiles_x_(width ? (width + tile_w_ - 1) / tile_w_ : 0),
      tiles_y_(height ? (height + tile_h_ - 1) / tile_h_ : 0) {}

void DirtyTileTracker::mark_tile(std::uint32_t tx, std::uint32_t ty,
                                 int priority) {
    if (tx >= tiles_x_ || ty >= tiles_y_) return;
    for (auto& d : dirty_) {
        if (d.coord.x == tx && d.coord.y == ty) {
            d.priority = std::max(d.priority, priority);
            return;
        }
    }
    dirty_.push_back(DirtyTile{TileCoord{tx, ty}, priority, next_seq_++});
}

void DirtyTileTracker::mark_rect(std::int64_t x, std::int64_t y,
                                 std::int64_t w, std::int64_t h, int priority) {
    if (w <= 0 || h <= 0 || width_ == 0 || height_ == 0) return;
    std::int64_t x0 = std::max<std::int64_t>(x, 0);
    std::int64_t y0 = std::max<std::int64_t>(y, 0);
    std::int64_t x1 = std::min<std::int64_t>(x + w, width_);
    std::int64_t y1 = std::min<std::int64_t>(y + h, height_);
    if (x1 <= x0 || y1 <= y0) return;
    auto tx0 = static_cast<std::uint32_t>(x0 / tile_w_);
    auto ty0 = static_cast<std::uint32_t>(y0 / tile_h_);
    auto tx1 = static_cast<std::uint32_t>((x1 - 1) / tile_w_);
    auto ty1 = static_cast<std::uint32_t>((y1 - 1) / tile_h_);
    for (std::uint32_t ty = ty0; ty <= ty1; ++ty)
        for (std::uint32_t tx = tx0; tx <= tx1; ++tx)
            mark_tile(tx, ty, priority);
}

void DirtyTileTracker::mark_all(int priority) {
    for (std::uint32_t ty = 0; ty < tiles_y_; ++ty)
        for (std::uint32_t tx = 0; tx < tiles_x_; ++tx)
            mark_tile(tx, ty, priority);
}

void DirtyTileTracker::clear() {
    dirty_.clear();
    next_seq_ = 1;
}

bool DirtyTileTracker::is_dirty(std::uint32_t tx, std::uint32_t ty) const {
    return std::any_of(dirty_.begin(), dirty_.end(), [&](const DirtyTile& d) {
        return d.coord.x == tx && d.coord.y == ty;
    });
}

std::uint64_t DirtyTileTracker::tile_bytes(std::uint32_t bpp,
                                           std::uint32_t samples) const {
    return static_cast<std::uint64_t>(tile_w_) * tile_h_ * bpp * samples;
}

std::uint64_t DirtyTileTracker::dirty_bytes(std::uint32_t bpp,
                                            std::uint32_t samples) const {
    return tile_bytes(bpp, samples) * dirty_.size();
}

std::vector<DirtyTile> DirtyTileTracker::ordered() const {
    std::vector<DirtyTile> out = dirty_;
    std::sort(out.begin(), out.end(), [](const DirtyTile& a, const DirtyTile& b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        return a.sequence < b.sequence;
    });
    return out;
}

ResolvePlan plan_resolves(const DirtyTileTracker& tracker,
                          std::uint64_t bytes_per_tile,
                          std::uint64_t budget_bytes_per_frame,
                          std::size_t max_tiles_per_batch) {
    ResolvePlan plan;
    if (max_tiles_per_batch == 0) max_tiles_per_batch = 1;
    std::uint64_t remaining = budget_bytes_per_frame;
    std::vector<TileCoord> batch;
    auto flush = [&]() {
        if (!batch.empty()) {
            plan.batches.push_back(batch);
            batch.clear();
        }
    };
    for (const DirtyTile& t : tracker.ordered()) {
        if (budget_bytes_per_frame == 0) {
            // Zero budget means no resolves this frame; defer, never drop.
            plan.deferred.push_back(t.coord);
            plan.bytes_deferred += bytes_per_tile;
            continue;
        }
        if (bytes_per_tile > budget_bytes_per_frame) {
            // Oversize single tile: schedule alone rather than deadlock,
            // but only one such tile per frame.
            if (plan.oversize_batches == 0 && plan.bytes_planned == 0) {
                flush();
                plan.batches.push_back({t.coord});
                plan.bytes_planned += bytes_per_tile;
                plan.oversize_batches++;
                remaining = 0;
            } else {
                plan.deferred.push_back(t.coord);
                plan.bytes_deferred += bytes_per_tile;
            }
            continue;
        }
        if (bytes_per_tile > remaining) {
            plan.deferred.push_back(t.coord);
            plan.bytes_deferred += bytes_per_tile;
            continue;
        }
        if (batch.size() >= max_tiles_per_batch) flush();
        batch.push_back(t.coord);
        remaining -= bytes_per_tile;
        plan.bytes_planned += bytes_per_tile;
    }
    flush();
    return plan;
}

}  // namespace div5::edram
