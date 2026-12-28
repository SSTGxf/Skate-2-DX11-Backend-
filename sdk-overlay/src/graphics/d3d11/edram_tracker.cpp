/**
 * @file        graphics/d3d11/edram_tracker.cpp
 * @brief       Where the latest contents of each EDRAM tile are, for avoiding copies.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/graphics/d3d11/edram_tracker.h>

#include <algorithm>
#include <utility>

#include <rex/assert.h>

namespace rex::graphics::d3d11 {

EdramTracker::EdramTracker(const Options& options, Executor& executor)
    : options_(options), executor_(executor) {
  targets_.emplace_back();
}

EdramTracker::Target EdramTracker::AddTarget(const TargetInfo& info) {
  auto state = std::make_unique<TargetState>();
  state->info = info;
  for (size_t i = 1; i < targets_.size(); ++i) {
    if (!targets_[i]) {
      targets_[i] = std::move(state);
      return Target(i);
    }
  }
  assert_true(targets_.size() < kFill);
  targets_.push_back(std::move(state));
  return Target(targets_.size() - 1);
}

void EdramTracker::RemoveTarget(Target target) {
  assert_false(IsReferenced(target));
  targets_[target].reset();
}

bool EdramTracker::IsReferenced(Target target) const {
  if (std::find(owners_.begin(), owners_.end(), target) != owners_.end()) {
    return true;
  }
  for (const auto& other : targets_) {
    if (!other) {
      continue;
    }
    for (uint32_t i = 0; i < 2; ++i) {
      if (other->pending_counts[i] && std::find(other->sources[i].begin(), other->sources[i].end(),
                                                target) != other->sources[i].end()) {
        return true;
      }
    }
  }
  return targets_[target]->HasPending();
}

EdramTracker::TileRectangle EdramTracker::GetTouchedTiles(const TargetInfo& info,
                                                          const Rectangle& rectangle) {
  TileRectangle tiles;
  if (rectangle.IsEmpty()) {
    return tiles;
  }
  tiles.left = rectangle.left / info.tile_width_pixels;
  tiles.top = rectangle.top / info.tile_height_pixels;
  tiles.right = std::min((rectangle.right + info.tile_width_pixels - 1) / info.tile_width_pixels,
                         info.pitch_tiles);
  tiles.bottom = (rectangle.bottom + info.tile_height_pixels - 1) / info.tile_height_pixels;
  return tiles;
}

EdramTracker::TileRectangle EdramTracker::GetCoveredTiles(const TargetInfo& info,
                                                          const Rectangle& rectangle) {
  TileRectangle tiles;
  if (rectangle.IsEmpty()) {
    return tiles;
  }
  tiles.left = (rectangle.left + info.tile_width_pixels - 1) / info.tile_width_pixels;
  tiles.top = (rectangle.top + info.tile_height_pixels - 1) / info.tile_height_pixels;
  tiles.right = std::min(rectangle.right / info.tile_width_pixels, info.pitch_tiles);
  tiles.bottom = rectangle.bottom / info.tile_height_pixels;
  return tiles;
}

template <typename F>
void EdramTracker::ForEachTile(const TargetInfo& info, const TileRectangle& rectangle,
                               F&& function) {
  for (uint32_t y = rectangle.top; y < rectangle.bottom; ++y) {
    uint32_t row = y * info.pitch_tiles;
    if (row >= kTileCount) {
      break;
    }
    for (uint32_t x = rectangle.left; x < rectangle.right && row + x < kTileCount; ++x) {
      function((info.base_tiles + row + x) & (kTileCount - 1), x, y);
    }
  }
}

void EdramTracker::SetSource(TargetState& target, uint32_t tile, uint32_t aspect_index,
                             Target source) {
  Target& current = target.sources[aspect_index][tile];
  if ((current != kNone) != (source != kNone)) {
    if (source != kNone) {
      ++target.pending_counts[aspect_index];
      ++statistics_.pending_tiles;
      statistics_.peak_pending_tiles =
          std::max(statistics_.peak_pending_tiles, statistics_.pending_tiles);
    } else {
      --target.pending_counts[aspect_index];
      --statistics_.pending_tiles;
    }
  }
  current = source;
}

EdramTracker::Target EdramTracker::FindSource(Target dest, uint8_t aspect, Target source,
                                              uint32_t tile) const {
  const TargetInfo& dest_info = targets_[dest]->info;
  uint32_t aspect_bits = GetAspectBits(dest_info, aspect);
  // The known bits are about the guest contents, so the same along the way.
  bool is_known =
      options_.known && (targets_[source]->known_bits[tile] & aspect_bits) == aspect_bits;
  while (true) {
    const TargetState& state = *targets_[source];
    uint8_t needed = GetNeededAspects(dest_info, aspect, state.info);
    Target next = state.sources[needed == kStencil][tile];
    if (next == kNone || next == kFill ||
        (needed == (kMain | kStencil) && state.sources[1][tile] != next)) {
      return is_known ? kFill : source;
    }
    if (next == dest) {
      return dest;
    }
    source = next;
  }
}

uint8_t EdramTracker::GetAspectsNeededByOwner(Target target, uint32_t tile) const {
  Target owner = owners_[tile];
  if (owner == kNone) {
    return 0;
  }
  struct Entry {
    Target target;
    uint8_t aspects;
  };
  // As there are no cycles between the aspects, this ends.
  std::array<Entry, 32> stack;
  uint32_t stack_size = 0;
  stack[stack_size++] = {owner, uint8_t(kMain | kStencil)};
  uint8_t needed = 0;
  while (stack_size) {
    Entry current = stack[--stack_size];
    if (current.target == target) {
      needed |= current.aspects;
    }
    const TargetState& state = *targets_[current.target];
    for (uint32_t i = 0; i < 2; ++i) {
      Target source = state.sources[i][tile];
      if (!(current.aspects & (1 << i)) || source == kNone || source == kFill) {
        continue;
      }
      assert_true(stack_size < stack.size());
      stack[stack_size++] = {source, GetNeededAspects(state.info, uint8_t(1 << i),
                                                      targets_[source]->info)};
    }
  }
  return needed;
}

void EdramTracker::SetOwner(Target dest, uint32_t start_tiles, uint32_t end_tiles) {
  assert_true(start_tiles <= end_tiles && end_tiles <= kTileCount);
  TargetState& dest_state = *targets_[dest];
  const uint32_t aspect_count = dest_state.info.is_depth ? 2 : 1;

  // What has to be copied, before changing anything.
  std::array<std::array<Target, 2>, kTileCount> new_sources;
  struct PreparedTarget {
    Target target;
    std::array<TileSet, 2> tiles;
  };
  std::vector<PreparedTarget> prepared_targets;
  auto prepare = [&](Target target, uint32_t aspect_index, uint32_t tile) {
    auto it = std::find_if(prepared_targets.begin(), prepared_targets.end(),
                           [target](const PreparedTarget& other) { return other.target == target; });
    if (it == prepared_targets.end()) {
      prepared_targets.push_back({target, {}});
      it = std::prev(prepared_targets.end());
    }
    it->tiles[aspect_index].Set(tile);
  };
  // Usually only a few targets have anything pending.
  std::vector<Target> other_pending_targets;
  for (size_t j = 1; j < targets_.size(); ++j) {
    if (targets_[j] && j != dest && targets_[j]->HasPending()) {
      other_pending_targets.push_back(Target(j));
    }
  }
  bool any_changed = false;
  for (uint32_t tile = start_tiles; tile < end_tiles; ++tile) {
    Target source = owners_[tile];
    if (source == dest) {
      continue;
    }
    any_changed = true;
    if (source == kNone) {
      new_sources[tile] = {kNone, kNone};
      continue;
    }
    statistics_.requested_tiles += aspect_count;
    const TargetInfo& source_info = targets_[source]->info;
    uint8_t changed = 0;
    for (uint32_t i = 0; i < aspect_count; ++i) {
      uint8_t aspect = uint8_t(1 << i);
      if (aspect == kMain && dest_state.info.is_depth_eager) {
        new_sources[tile][i] = source;
        changed |= aspect;
        uint8_t needed = GetNeededAspects(dest_state.info, aspect, source_info);
        for (uint32_t j = 0; j < 2; ++j) {
          if (needed & (1 << j)) {
            prepare(source, j, tile);
          }
        }
        continue;
      }
      new_sources[tile][i] = FindSource(dest, aspect, source, tile);
      if (new_sources[tile][i] != dest) {
        changed |= aspect;
      }
    }
    if (!changed) {
      continue;
    }
    // What's going to be replaced in the destination may still have to be copied from it.
    for (Target j : other_pending_targets) {
      const TargetState& other = *targets_[j];
      for (uint32_t i = 0; i < 2; ++i) {
        if (other.sources[i][tile] == dest &&
            (GetNeededAspects(other.info, uint8_t(1 << i), dest_state.info) & changed)) {
          prepare(j, i, tile);
        }
      }
    }
  }
  if (!any_changed) {
    return;
  }
  for (const PreparedTarget& prepared : prepared_targets) {
    Materialize(prepared.target, prepared.tiles[0], prepared.tiles[1]);
  }

  dest_state.is_prepared = false;
  dest_state.materialization_count = 0;
  for (uint32_t tile = start_tiles; tile < end_tiles; ++tile) {
    Target source = owners_[tile];
    if (source == dest) {
      continue;
    }
    owners_[tile] = dest;
    if (source == kNone) {
      SetSource(dest_state, tile, 0, kNone);
      SetSource(dest_state, tile, 1, kNone);
      dest_state.known_bits[tile] = 0;
      continue;
    }
    const TargetState& source_state = *targets_[source];
    for (uint32_t i = 0; i < aspect_count; ++i) {
      if (new_sources[tile][i] == dest) {
        // The contents, or what they have to be copied from, are the same as before.
        ++statistics_.returned_tiles;
        continue;
      }
      if (!i && dest_state.info.is_depth_eager) {
        ++statistics_.copied_tiles;
        ++statistics_.copied_main_tiles;
        SetSource(dest_state, tile, i, kNone);
      } else {
        ++statistics_.deferred_tiles;
        SetSource(dest_state, tile, i, new_sources[tile][i]);
      }
      uint32_t bits = GetAspectBits(dest_state.info, uint8_t(1 << i));
      dest_state.known_bits[tile] =
          (dest_state.known_bits[tile] & ~bits) | (source_state.known_bits[tile] & bits);
      dest_state.known_values[tile] =
          (dest_state.known_values[tile] & ~bits) | (source_state.known_values[tile] & bits);
    }
  }

  // Discard what was only needed by the previous owners.
  for (Target j : other_pending_targets) {
    TargetState& other = *targets_[j];
    if (!other.HasPending()) {
      continue;
    }
    for (uint32_t tile = start_tiles; tile < end_tiles; ++tile) {
      if (other.sources[0][tile] == kNone && other.sources[1][tile] == kNone) {
        continue;
      }
      uint8_t needed = GetAspectsNeededByOwner(j, tile);
      for (uint32_t i = 0; i < 2; ++i) {
        if (!(needed & (1 << i)) && other.sources[i][tile] != kNone) {
          ++statistics_.dead_tiles;
          SetSource(other, tile, i, kNone);
          other.known_bits[tile] &= ~GetAspectBits(other.info, uint8_t(1 << i));
        }
      }
    }
  }
}

void EdramTracker::Materialize(Target target, const TileSet& main, const TileSet& stencil) {
  TargetState& state = *targets_[target];
  if (!state.HasPending()) {
    return;
  }
  std::array<TileSet, 2> tiles = {main, stencil};

  // Get the sources ready, and check if there's anything to do.
  struct SourceTiles {
    Target source;
    std::array<TileSet, 2> tiles;
  };
  std::vector<SourceTiles> sources;
  bool any_copies = false, any_fills = false;
  for (uint32_t i = 0; i < 2; ++i) {
    if (!state.pending_counts[i]) {
      continue;
    }
    tiles[i].ForEach([&](uint32_t tile) {
      Target source = state.sources[i][tile];
      if (source == kNone) {
        return;
      }
      if (source == kFill) {
        any_fills = true;
        return;
      }
      any_copies = true;
      const TargetState& source_state = *targets_[source];
      uint8_t needed = GetNeededAspects(state.info, uint8_t(1 << i), source_state.info);
      for (uint32_t j = 0; j < 2; ++j) {
        if (!(needed & (1 << j)) || source_state.sources[j][tile] == kNone) {
          continue;
        }
        auto it = std::find_if(sources.begin(), sources.end(), [source](const SourceTiles& other) {
          return other.source == source;
        });
        if (it == sources.end()) {
          sources.push_back({source, {}});
          it = std::prev(sources.end());
        }
        it->tiles[j].Set(tile);
      }
    });
  }
  if (!any_copies && !any_fills) {
    return;
  }
  for (const SourceTiles& source : sources) {
    Materialize(source.source, source.tiles[0], source.tiles[1]);
  }

  if (any_fills) {
    // Clearing everything at once is faster than parts of it, and it's cheap.
    std::vector<Run> runs;
    for (uint32_t tile = 0; tile < kTileCount; ++tile) {
      uint8_t aspects = uint8_t((state.sources[0][tile] == kFill ? kMain : 0) |
                                (state.sources[1][tile] == kFill ? kStencil : 0));
      if (!aspects) {
        continue;
      }
      uint32_t bits = ((aspects & kMain) ? GetAspectBits(state.info, kMain) : 0) |
                      ((aspects & kStencil) ? GetAspectBits(state.info, kStencil) : 0);
      uint32_t value = state.known_values[tile] & bits;
      assert_true((state.known_bits[tile] & bits) == bits);
      if (runs.empty() || runs.back().end_tiles != tile || runs.back().aspects != aspects ||
          runs.back().value != value) {
        Run run;
        run.start_tiles = tile;
        run.source = kFill;
        run.aspects = aspects;
        run.value = value;
        runs.push_back(run);
      }
      runs.back().end_tiles = tile + 1;
      for (uint32_t i = 0; i < 2; ++i) {
        if (aspects & (1 << i)) {
          ++statistics_.filled_tiles;
          SetSource(state, tile, i, kNone);
        }
      }
    }
    executor_.FillTiles(target, runs);
    ++statistics_.materializations;
  }

  if (any_copies) {
    std::vector<Run> runs;
    // The last run of each aspect, with the main aspect also for both.
    std::array<size_t, 2> last_runs = {SIZE_MAX, SIZE_MAX};
    auto append = [&](uint32_t tile, uint32_t aspect_index, const Run& run) {
      size_t& last = last_runs[aspect_index];
      if (last != SIZE_MAX) {
        Run& last_run = runs[last];
        if (last_run.end_tiles == tile && last_run.source == run.source &&
            last_run.aspects == run.aspects &&
            last_run.stencil_known_bits == run.stencil_known_bits && last_run.value == run.value) {
          ++last_run.end_tiles;
          return;
        }
      }
      last = runs.size();
      runs.push_back(run);
      runs.back().start_tiles = tile;
      runs.back().end_tiles = tile + 1;
    };
    for (uint32_t tile = 0; tile < kTileCount; ++tile) {
      std::array<Target, 2> tile_sources = {kNone, kNone};
      for (uint32_t i = 0; i < 2; ++i) {
        if (state.pending_counts[i] && tiles[i].Get(tile)) {
          tile_sources[i] = state.sources[i][tile];
        }
      }
      if (tile_sources[0] == kNone && tile_sources[1] == kNone) {
        continue;
      }
      Run run;
      if (tile_sources[1] != kNone && options_.known) {
        run.stencil_known_bits = uint8_t(state.known_bits[tile]);
        run.value = state.known_values[tile] & run.stencil_known_bits;
      }
      if (tile_sources[0] == tile_sources[1]) {
        run.source = tile_sources[0];
        run.aspects = kMain | kStencil;
        append(tile, 0, run);
      } else {
        if (tile_sources[1] != kNone) {
          run.source = tile_sources[1];
          run.aspects = kStencil;
          append(tile, 1, run);
        }
        if (tile_sources[0] != kNone) {
          Run main_run;
          main_run.source = tile_sources[0];
          main_run.aspects = kMain;
          append(tile, 0, main_run);
        }
      }
      for (uint32_t i = 0; i < 2; ++i) {
        if (tile_sources[i] != kNone) {
          ++statistics_.copied_tiles;
          ++(i ? statistics_.copied_stencil_tiles : statistics_.copied_main_tiles);
          SetSource(state, tile, i, kNone);
        }
      }
    }
    executor_.CopyTiles(target, runs);
    ++statistics_.materializations;
  }
}

void EdramTracker::MaterializeAll(Target target) {
  TileSet all;
  all.bits.fill(UINT64_MAX);
  Materialize(target, all, all);
}

bool EdramTracker::NeedsPrepareDraw(Target target, const Rectangle& touched, uint8_t aspects,
                                    uint8_t written, bool& is_coverage_useful_out) const {
  const TargetState& state = *targets_[target];
  is_coverage_useful_out = state.HasPending();
  if (state.is_prepared && state.prepared_rectangle.Contains(touched) &&
      !(aspects & ~state.prepared_aspects) && !(written & ~state.prepared_written)) {
    is_coverage_useful_out = false;
    return false;
  }
  return true;
}

void EdramTracker::PrepareDraw(Target target, const Draw& draw) {
  TargetState& state = *targets_[target];
  const TargetInfo& info = state.info;
  TileRectangle touched = GetTouchedTiles(info, draw.touched);
  TileRectangle covered;
  if (options_.overwrite) {
    covered = GetCoveredTiles(info, draw.covered);
  }
  uint8_t aspects = draw.aspects;
  uint8_t overwritten = draw.overwritten;
  if (info.is_depth && !options_.stencil) {
    // Depth and stencil are always copied together.
    aspects = kMain | kStencil;
    if (overwritten != aspects) {
      overwritten = 0;
    }
  }

  if (state.HasPending()) {
    std::array<TileSet, 2> needed;
    ForEachTile(info, touched, [&](uint32_t tile, uint32_t x, uint32_t y) {
      if (owners_[tile] != target) {
        return;
      }
      bool is_covered = covered.Contains(x, y);
      for (uint32_t i = 0; i < 2; ++i) {
        if (!(aspects & (1 << i)) || state.sources[i][tile] == kNone) {
          continue;
        }
        if (is_covered && (overwritten & (1 << i))) {
          ++statistics_.overwritten_tiles;
          SetSource(state, tile, i, kNone);
        } else {
          needed[i].Set(tile);
        }
      }
    });
    if (!options_.lazy) {
      MaterializeAll(target);
    } else if (!needed[0].IsEmpty() || !needed[1].IsEmpty()) {
      // Many small copies are slower than a large one.
      if (options_.batching && ++state.materialization_count > 2) {
        for (uint32_t i = 0; i < 2; ++i) {
          if (!needed[i].IsEmpty()) {
            needed[i].bits.fill(UINT64_MAX);
          }
        }
      }
      Materialize(target, needed[0], needed[1]);
    }
  }

  // Now the values that are not known anymore.
  const StencilWrite& stencil = draw.stencil;
  ForEachTile(info, touched, [&](uint32_t tile, uint32_t x, uint32_t y) {
    uint32_t& known_bits = state.known_bits[tile];
    if (owners_[tile] != target) {
      return;
    }
    if (draw.written & kMain) {
      known_bits &= ~GetAspectBits(info, kMain);
    }
    if (draw.written & kStencil) {
      if (options_.known && (overwritten & kStencil) && covered.Contains(x, y)) {
        known_bits |= 0xFF;
        state.known_values[tile] = (state.known_values[tile] & ~UINT32_C(0xFF)) |
                                   draw.stencil_value;
        return;
      }
      uint32_t value = state.known_values[tile];
      uint32_t changed = stencil.may_set_any ? 0xFF : 0;
      if (stencil.may_zero) {
        changed |= value;
      }
      for (uint32_t i = 0; i < stencil.replace_count; ++i) {
        changed |= value ^ stencil.replace_values[i];
      }
      known_bits &= ~(changed & stencil.write_mask);
    }
  });

  // The next draws are usually the same in this regard. Known stencil values are changed
  // in different ways, so they are checked every time.
  if (!(draw.written & kStencil)) {
    if (state.is_prepared && draw.touched.Contains(state.prepared_rectangle) &&
        !(state.prepared_aspects & ~draw.aspects) && !(state.prepared_written & ~draw.written)) {
      state.is_prepared = false;
    }
    if (!state.is_prepared) {
      state.is_prepared = true;
      state.prepared_rectangle = draw.touched;
      state.prepared_aspects = draw.aspects;
      state.prepared_written = draw.written;
    }
  }
}

bool EdramTracker::Clear(Target target, const Rectangle& rectangle, uint32_t value,
                         bool is_value_uniform) {
  TargetState& state = *targets_[target];
  const TargetInfo& info = state.info;
  TileRectangle touched = GetTouchedTiles(info, rectangle);
  TileRectangle covered = GetCoveredTiles(info, rectangle);
  const uint32_t aspect_count = info.is_depth ? 2 : 1;
  // Tiles only partially inside need the remaining contents.
  std::array<TileSet, 2> needed;
  bool all_covered = true;
  ForEachTile(info, touched, [&](uint32_t tile, uint32_t x, uint32_t y) {
    if (owners_[tile] != target) {
      return;
    }
    bool is_covered = covered.Contains(x, y);
    all_covered &= is_covered;
    for (uint32_t i = 0; i < aspect_count; ++i) {
      if (state.sources[i][tile] == kNone) {
        continue;
      }
      if (is_covered && options_.clear) {
        ++statistics_.cleared_tiles;
        SetSource(state, tile, i, kNone);
      } else {
        needed[i].Set(tile);
      }
    }
  });
  if (options_.lazy) {
    Materialize(target, needed[0], needed[1]);
  } else {
    MaterializeAll(target);
  }
  bool defer = options_.lazy && options_.clear && options_.known && is_value_uniform &&
               all_covered && !info.is_depth_eager;
  ForEachTile(info, touched, [&](uint32_t tile, uint32_t x, uint32_t y) {
    if (owners_[tile] != target) {
      return;
    }
    if (options_.known && is_value_uniform && covered.Contains(x, y)) {
      state.known_bits[tile] = UINT32_MAX;
      state.known_values[tile] = value;
    } else {
      state.known_bits[tile] = 0;
    }
    if (defer) {
      for (uint32_t i = 0; i < aspect_count; ++i) {
        SetSource(state, tile, i, kFill);
      }
    }
  });
  state.is_prepared = false;
  return defer;
}

void EdramTracker::PrepareRead(uint32_t base_tiles, uint32_t row_length_tiles, uint32_t rows,
                               uint32_t pitch_tiles) {
  struct TargetTiles {
    Target target;
    TileSet tiles;
  };
  std::vector<TargetTiles> targets;
  for (uint32_t y = 0; y < rows; ++y) {
    for (uint32_t x = 0; x < row_length_tiles; ++x) {
      uint32_t tile = (base_tiles + y * pitch_tiles + x) & (kTileCount - 1);
      Target target = owners_[tile];
      if (target == kNone || !targets_[target]->HasPending()) {
        continue;
      }
      auto it = std::find_if(targets.begin(), targets.end(), [target](const TargetTiles& other) {
        return other.target == target;
      });
      if (it == targets.end()) {
        targets.push_back({target, {}});
        it = std::prev(targets.end());
      }
      it->tiles.Set(tile);
    }
  }
  for (const TargetTiles& target : targets) {
    Materialize(target.target, target.tiles, target.tiles);
  }
}

bool EdramTracker::CanFillWhole(Target target, const std::vector<Run>& runs) const {
  const TargetState& state = *targets_[target];
  if (state.info.is_depth_eager || runs.empty()) {
    return false;
  }
  TileSet filled;
  for (const Run& run : runs) {
    if (run.aspects != runs.front().aspects || run.value != runs.front().value) {
      return false;
    }
    for (uint32_t tile = run.start_tiles; tile < run.end_tiles; ++tile) {
      filled.Set(tile);
    }
  }
  for (uint32_t tile = 0; tile < kTileCount; ++tile) {
    if (!filled.Get(tile) && owners_[tile] == target) {
      return false;
    }
  }
  // Also what other targets have to get from this one.
  for (size_t j = 1; j < targets_.size(); ++j) {
    if (!targets_[j] || j == target || !targets_[j]->HasPending()) {
      continue;
    }
    for (uint32_t i = 0; i < 2; ++i) {
      for (uint32_t tile = 0; tile < kTileCount; ++tile) {
        if (targets_[j]->sources[i][tile] == target && !filled.Get(tile)) {
          return false;
        }
      }
    }
  }
  return true;
}

}  // namespace rex::graphics::d3d11
