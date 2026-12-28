// Included in d3d11_unit_test.cpp. Random sequences of owner changes, draws, clears and
// resolves on a model of the EDRAM, with the contents of the textures checked every time
// they are used.

class EdramModel final : public EdramTracker::Executor {
 public:
  using Target = EdramTracker::Target;
  // Different values in a tile are represented by two samples.
  using Samples = std::array<uint32_t, 2>;

  EdramModel(const EdramTracker::Options& options, uint32_t seed)
      : tracker(options, *this), random_(seed) {
    static const struct {
      uint32_t base, pitch, width, height;
      bool is_depth, is_64bpp, is_eager;
    } kTargets[] = {
        {0, 16, 80, 16, false, false, false},  {0, 29, 40, 8, false, false, false},
        {1024, 29, 40, 8, true, false, false}, {1024, 16, 80, 16, true, false, false},
        {0, 7, 80, 16, true, false, false},    {0, 32, 40, 16, false, true, false},
        {720, 16, 80, 16, true, false, true},  {1900, 13, 80, 8, true, false, false},
        {1024, 8, 80, 16, false, false, false}};
    contents_.resize(1);
    for (const auto& target : kTargets) {
      EdramTracker::TargetInfo info;
      info.base_tiles = target.base;
      info.pitch_tiles = target.pitch;
      info.tile_width_pixels = target.width;
      info.tile_height_pixels = target.height;
      info.is_depth = target.is_depth;
      info.is_64bpp = target.is_64bpp;
      info.is_depth_eager = target.is_eager;
      targets.push_back(tracker.AddTarget(info));
      infos_.push_back(info);
      contents_.emplace_back(2048);
    }
  }

  void CopyTiles(Target dest, const std::vector<EdramTracker::Run>& runs) override {
    for (const EdramTracker::Run& run : runs) {
      ++copy_runs;
      uint32_t bits = GetBits(dest, run.aspects);
      CHECK(run.source != dest && run.source != EdramTracker::kFill && bits);
      for (uint32_t tile = run.start_tiles; tile < run.end_tiles; ++tile) {
        copied_tiles += std::popcount(run.aspects);
        for (uint32_t i = 0; i < 2; ++i) {
          uint32_t value = contents_[run.source][tile][i];
          if (run.aspects & EdramTracker::kStencil) {
            value = (value & ~uint32_t(run.stencil_known_bits)) | run.value;
          }
          uint32_t& to = contents_[dest][tile][i];
          to = (to & ~bits) | (value & bits);
        }
      }
    }
  }
  void FillTiles(Target dest, const std::vector<EdramTracker::Run>& runs) override {
    bool is_whole = tracker.CanFillWhole(dest, runs);
    whole_fills += is_whole;
    for (const EdramTracker::Run& run : runs) {
      uint32_t bits = GetBits(dest, run.aspects);
      for (uint32_t tile = is_whole ? 0 : run.start_tiles; tile < (is_whole ? 2048 : run.end_tiles);
           ++tile) {
        for (uint32_t& to : contents_[dest][tile]) {
          to = (to & ~bits) | (run.value & bits);
        }
      }
    }
  }

  void Step() {
    uint32_t operation = Random(16);
    size_t index = Random(uint32_t(targets.size()));
    Target target = targets[index];
    const EdramTracker::TargetInfo& info = infos_[index];
    EdramTracker::Rectangle rectangle = RandomRectangle(info);
    if (operation < 11) {
      Draw(target, info, rectangle);
    } else if (operation < 13) {
      Claim(target, info, rectangle.bottom);
      uint32_t value = Random(2) ? Random(4) * 0x55 : Random(UINT32_MAX);
      bool is_uniform = !info.is_64bpp || Random(2);
      uint32_t second = is_uniform ? value : ~value;
      bool deferred = tracker.Clear(target, rectangle, value, is_uniform);
      ForEachOwnedTile(target, info, rectangle, [&](uint32_t tile, bool is_covered) {
        Samples values = {value, is_covered ? second : memory[tile][1]};
        if (!is_covered) {
          Check(target, tile, UINT32_MAX);
        }
        memory[tile] = values;
        if (!deferred) {
          contents_[target][tile] = values;
        }
      });
    } else {
      uint32_t base = Random(2048), pitch = 1 + Random(40), rows = 1 + Random(50);
      uint32_t length = 1 + Random(pitch);
      tracker.PrepareRead(base, length, rows, pitch);
      for (uint32_t y = 0; y < rows; ++y) {
        for (uint32_t x = 0; x < length; ++x) {
          uint32_t tile = (base + y * pitch + x) & 2047;
          if (tracker.owner(tile)) {
            Check(tracker.owner(tile), tile, UINT32_MAX);
          }
        }
      }
    }
    // What's known must be true.
    for (uint32_t tile = Random(16); tile < 2048; tile += 16) {
      Target owner = tracker.owner(tile);
      if (owner) {
        for (uint32_t value : memory[tile]) {
          CHECK(!((value ^ tracker.GetKnownValue(owner, tile)) & tracker.GetKnownBits(owner, tile)));
        }
      }
    }
  }

  EdramTracker tracker;
  std::vector<Target> targets;
  std::array<Samples, 2048> memory{};
  uint64_t copied_tiles = 0, copy_runs = 0, whole_fills = 0;

 private:
  uint32_t Random(uint32_t count) {
    random_ = random_ * UINT64_C(6364136223846793005) + 1442695040888963407;
    return uint32_t(random_ >> 33) % count;
  }
  uint32_t GetBits(Target target, uint8_t aspects) const {
    if (!infos_[target - 1].is_depth) {
      CHECK(aspects == EdramTracker::kMain);
      return UINT32_MAX;
    }
    return ((aspects & EdramTracker::kMain) ? 0xFFFFFF00 : 0) |
           ((aspects & EdramTracker::kStencil) ? 0xFF : 0);
  }
  void Check(Target target, uint32_t tile, uint32_t bits) {
    for (uint32_t i = 0; i < 2; ++i) {
      CHECK(!((contents_[target][tile][i] ^ memory[tile][i]) & bits));
    }
  }
  EdramTracker::Rectangle RandomRectangle(const EdramTracker::TargetInfo& info) {
    uint32_t width = info.pitch_tiles * info.tile_width_pixels;
    uint32_t height = (2048 / info.pitch_tiles) * info.tile_height_pixels;
    EdramTracker::Rectangle rectangle;
    rectangle.right = width;
    rectangle.bottom = Random(4) ? std::min(height, info.tile_height_pixels * (1 + Random(50)))
                                 : height;
    if (!Random(3)) {
      rectangle.left = Random(width);
      rectangle.right = rectangle.left + 1 + Random(width - rectangle.left);
      rectangle.top = Random(rectangle.bottom);
      rectangle.bottom = rectangle.top + 1 + Random(rectangle.bottom - rectangle.top);
    }
    return rectangle;
  }
  void Claim(Target target, const EdramTracker::TargetInfo& info, uint32_t height) {
    uint32_t length = std::min(
        (height + info.tile_height_pixels - 1) / info.tile_height_pixels * info.pitch_tiles,
        UINT32_C(2048));
    uint32_t end = info.base_tiles + length;
    SetOwner(target, info, info.base_tiles, std::min(end, UINT32_C(2048)));
    if (end > 2048) {
      SetOwner(target, info, 0, end - 2048);
    }
  }
  void SetOwner(Target target, const EdramTracker::TargetInfo& info, uint32_t start,
                uint32_t end) {
    std::array<Target, 2048> previous{};
    for (uint32_t tile = start; tile < end; ++tile) {
      previous[tile] = tracker.owner(tile);
    }
    tracker.SetOwner(target, start, end);
    for (uint32_t tile = start; tile < end; ++tile) {
      CHECK(tracker.owner(tile) == target);
      if (!previous[tile]) {
        memory[tile] = contents_[target][tile];
      } else if (info.is_depth_eager && previous[tile] != target) {
        for (uint32_t i = 0; i < 2; ++i) {
          uint32_t& to = contents_[target][tile][i];
          to = (to & 0xFF) | (contents_[previous[tile]][tile][i] & 0xFFFFFF00);
        }
      }
    }
  }
  template <typename F>
  void ForEachOwnedTile(Target target, const EdramTracker::TargetInfo& info,
                        const EdramTracker::Rectangle& rectangle, F&& function) {
    for (uint32_t i = 0; i < 2048; ++i) {
      uint32_t left = i % info.pitch_tiles * info.tile_width_pixels;
      uint32_t top = i / info.pitch_tiles * info.tile_height_pixels;
      uint32_t right = left + info.tile_width_pixels, bottom = top + info.tile_height_pixels;
      uint32_t tile = (info.base_tiles + i) & 2047;
      if (tracker.owner(tile) != target || left >= rectangle.right || top >= rectangle.bottom ||
          right <= rectangle.left || bottom <= rectangle.top) {
        continue;
      }
      function(tile, left >= rectangle.left && top >= rectangle.top && right <= rectangle.right &&
                         bottom <= rectangle.bottom);
    }
  }
  void Draw(Target target, const EdramTracker::TargetInfo& info,
            const EdramTracker::Rectangle& rectangle) {
    Claim(target, info, rectangle.bottom);
    EdramTracker::Draw draw;
    draw.touched = rectangle;
    if (Random(2)) {
      draw.covered = rectangle;
      draw.covered.left += Random(3) ? 0 : 5;
    }
    draw.aspects = info.is_depth ? uint8_t(1 + Random(3)) : EdramTracker::kMain;
    draw.written = draw.aspects & uint8_t(Random(4));
    draw.overwritten = draw.written & uint8_t(Random(4));
    if (draw.covered.IsEmpty()) {
      draw.overwritten = 0;
    }
    uint32_t operation = Random(4);
    uint8_t reference = uint8_t(Random(2) ? 1 << Random(8) : Random(256));
    draw.stencil_value = reference;
    draw.stencil.write_mask = uint8_t(Random(2) ? 0xFF : Random(256));
    if (draw.overwritten & EdramTracker::kStencil) {
      operation = 0;
      draw.stencil.write_mask = 0xFF;
    }
    draw.stencil.may_set_any = operation == 1;
    draw.stencil.may_zero = operation == 2;
    if (operation == 0) {
      draw.stencil.replace_values[draw.stencil.replace_count++] = reference;
    }
    bool is_coverage_useful;
    if (tracker.NeedsPrepareDraw(target, draw.touched, draw.aspects, draw.written,
                                 is_coverage_useful)) {
      if (!is_coverage_useful && Random(2)) {
        draw.covered = {};
        draw.overwritten = 0;
      }
      tracker.PrepareDraw(target, draw);
    }
    uint32_t aspect_bits = GetBits(target, draw.aspects);
    uint32_t overwritten_bits = draw.overwritten ? GetBits(target, draw.overwritten) : 0;
    ForEachOwnedTile(target, info, rectangle, [&](uint32_t tile, bool) {
      uint32_t index = (tile - info.base_tiles) & 2047;
      uint32_t left = index % info.pitch_tiles * info.tile_width_pixels;
      uint32_t top = index / info.pitch_tiles * info.tile_height_pixels;
      bool is_covered = left >= draw.covered.left && top >= draw.covered.top &&
                        left + info.tile_width_pixels <= draw.covered.right &&
                        top + info.tile_height_pixels <= draw.covered.bottom;
      uint32_t replaced_bits = is_covered ? overwritten_bits : 0;
      Check(target, tile, aspect_bits & ~replaced_bits);
      for (uint32_t i = 0; i < 2; ++i) {
        uint32_t& to = contents_[target][tile][i];
        uint32_t old_value = to;
        bool is_written = is_covered || Random(2);
        for (uint8_t aspect : {EdramTracker::kMain, EdramTracker::kStencil}) {
          if (!(draw.written & aspect)) {
            continue;
          }
          uint32_t bits = GetBits(target, aspect);
          uint32_t value = Random(UINT32_MAX) * 2 + Random(2);
          if (aspect == EdramTracker::kStencil) {
            bits = draw.stencil.write_mask;
            value = operation == 0 ? reference : operation == 1 ? ~old_value : 0;
            if (operation == 3) {
              continue;
            }
          }
          if (is_written || (is_covered && (draw.overwritten & aspect))) {
            to = (to & ~bits) | (value & bits);
          }
        }
        uint32_t used_bits = aspect_bits;
        memory[tile][i] = (memory[tile][i] & ~used_bits) | (to & used_bits);
      }
    });
  }

  uint64_t random_;
  std::vector<EdramTracker::TargetInfo> infos_;
  std::vector<std::vector<Samples>> contents_;
};

void TestEdramTracker(uint32_t sequences = 2, uint32_t steps = 250) {
  uint64_t copied_tiles[64] = {};
  for (uint32_t mask = 0; mask < 64; ++mask) {
    EdramTracker::Options options;
    options.clear = mask & 1;
    options.overwrite = mask & 2;
    options.lazy = mask & 4;
    options.stencil = mask & 8;
    options.known = mask & 16;
    options.batching = mask & 32;
    for (uint32_t i = 0; i < sequences; ++i) {
      EdramModel model(options, 1 + i);
      for (uint32_t j = 0; j < steps; ++j) {
        model.Step();
      }
      copied_tiles[mask] += model.tracker.statistics().copied_tiles;
    }
  }
  // Has to have an effect.
  CHECK(copied_tiles[0b111111] * 2 < copied_tiles[0]);
  std::printf("EDRAM tracker: %llu tiles copied, %llu without optimizations\n",
              (unsigned long long)(copied_tiles[0b111111]), (unsigned long long)(copied_tiles[0]));

  // The usual case: the color buffer extending over the depth buffer, without changing it.
  EdramTracker::Options options;
  options.clear = options.overwrite = options.lazy = options.stencil = options.known = true;
  EdramModel model(options, 1);
  EdramTracker& tracker = model.tracker;
  EdramTracker::Target color = model.targets[1], depth = model.targets[2],
                       post_processing = model.targets[0];
  tracker.SetOwner(color, 0, 1024);
  tracker.SetOwner(depth, 1024, 2048);
  for (uint32_t i = 0; i < 4; ++i) {
    tracker.SetOwner(post_processing, 0, 2048);
    EdramTracker::Draw draw;
    draw.touched = draw.covered = {0, 0, 1280, 720};
    draw.aspects = draw.written = draw.overwritten = EdramTracker::kMain;
    tracker.PrepareDraw(post_processing, draw);
    tracker.SetOwner(depth, 1024, 2048);
    draw.touched = {0, 0, 1160, 200};
    draw.covered = {};
    draw.aspects = EdramTracker::kMain | EdramTracker::kStencil;
    draw.written = draw.overwritten = 0;
    tracker.PrepareDraw(depth, draw);
  }
  CHECK(tracker.statistics().copied_tiles == 0);
  CHECK(tracker.statistics().filled_tiles == 0);
}
