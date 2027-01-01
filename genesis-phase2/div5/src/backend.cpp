#include "div5/backend.hpp"

#include "div5/targets.hpp"

namespace div5::backend {
namespace {

edram::SurfaceDesc surface(const char* name, edram::SurfaceKind kind,
                           std::uint32_t w, std::uint32_t h, bool pinned,
                           int priority) {
    edram::SurfaceDesc d;
    d.name = name;
    d.kind = kind;
    d.width = w;
    d.height = h;
    d.bytes_per_pixel = 4;
    d.samples = 1;
    d.pinned = pinned;
    d.priority = priority;
    return d;
}

}  // namespace

BackendEngine::BackendEngine(BackendConfig cfg)
    : cfg_(cfg),
      residency_(edram::kXbox360EdramBytes),
      tiles_(cfg.width, cfg.height, cfg.tile_width, cfg.tile_height),
      pacer_(targets::is_allowed_target_fps(cfg.target_fps)
                 ? static_cast<double>(cfg.target_fps)
                 : 60.0),
      validator_(cfg.validator) {
    if (!targets::is_allowed_target_fps(cfg_.target_fps)) {
        error_ = "target_fps must be 60, 30, or 20";
        return;
    }
    // Guest surfaces resident in EDRAM: color + depth pinned at frame
    // size, a half-size resolve target admitted with eviction allowed.
    std::string err;
    if (!residency_.admit(surface("color", edram::SurfaceKind::Color,
                                  cfg_.width, cfg_.height, true, 10),
                          &err) ||
        !residency_.admit(surface("depth", edram::SurfaceKind::Depth,
                                  cfg_.width, cfg_.height, true, 9),
                          &err)) {
        error_ = "EDRAM residency admission failed: " + err;
        return;
    }
    residency_.admit_with_eviction(
        surface("resolve", edram::SurfaceKind::ResolveTarget,
                cfg_.width / 2, cfg_.height / 2, false, 1),
        nullptr, nullptr);
    valid_ = true;
}

void BackendEngine::reset() { *this = BackendEngine(cfg_); }

overlay::OverlayState BackendEngine::step(const FrameInput& in) {
    overlay::OverlayState out;
    out.valid = valid_;
    out.frame_index = frame_index_++;
    out.target_fps = cfg_.target_fps;
    if (!valid_) {
        out.violations.push_back("invalid_backend_config:" + error_);
        return out;
    }

    if (in.observation) validator_.observe(*in.observation);

    const bool can_navigate = validator_.can_send_navigation_input(in.t_ms);
    const bool can_skate = validator_.can_send_skating_input(in.t_ms);
    const bool can_time = validator_.can_start_benchmark_timing(in.t_ms);
    const bool must_stop = validator_.must_stop_inputs(in.t_ms);
    const bool dead = validator_.process_dead();

    auto at = [&](const char* what) {
        return std::string(what) + "@" + std::to_string(in.t_ms) + "ms";
    };
    if (dead && (in.attempt_navigation_input || in.attempt_skating_input ||
                 in.attempt_benchmark_timing)) {
        violations_.push_back(at("input_after_death"));
    } else {
        if (in.attempt_navigation_input && !can_navigate)
            violations_.push_back(at("blind_navigation_input"));
        if (in.attempt_skating_input && !can_skate)
            violations_.push_back(at("skating_before_gameplay"));
        if (in.attempt_benchmark_timing && !can_time)
            violations_.push_back(at("timing_before_gameplay"));
    }
    if (in.attempt_benchmark_timing && can_time) timing_started_ = true;

    // EDRAM: mark this frame's dirty rects and plan resolves under the
    // per-frame budget. Deferred tiles stay dirty for the next frame:
    // deferred, never dropped.
    for (const auto& r : in.dirty_rects)
        tiles_.mark_rect(r.x, r.y, r.w, r.h, r.priority);
    const std::uint64_t bytes_per_tile = tiles_.tile_bytes(4, 1);
    edram::ResolvePlan plan =
        edram::plan_resolves(tiles_, bytes_per_tile, cfg_.resolve_budget_bytes);
    std::size_t planned_tiles = 0;
    for (const auto& batch : plan.batches) planned_tiles += batch.size();
    out.dirty_tiles = tiles_.dirty_count();
    out.resolve_batches = plan.batches.size();
    out.deferred_tiles = plan.deferred.size();
    out.resolve_bytes_planned = plan.bytes_planned;
    out.resolve_bytes_deferred = plan.bytes_deferred;
    // Retire planned tiles; re-mark deferred ones for next frame.
    std::vector<edram::DirtyTile> before = tiles_.ordered();
    tiles_.clear();
    for (const auto& d : plan.deferred) {
        int priority = 0;
        for (const auto& b : before)
            if (b.coord == d) priority = b.priority;
        tiles_.mark_tile(d.x, d.y, priority);
    }
    (void)planned_tiles;

    // Pacing: reserve a slot only while inputs are not stopped. A dead
    // or unknown screen must not accumulate benchmark pacing evidence.
    if (!must_stop) {
        pacer_.acquire(in.present_ns);
        pacer_.record_present(in.present_ns);
    }
    out.synthetic_measured_fps = pacer_.measured_fps_ema();
    out.missed_deadlines = pacer_.missed_deadlines();
    out.pacing_resyncs = pacer_.resyncs();

    out.screen_state = validator_.state_at(in.t_ms);
    out.can_send_navigation_input = can_navigate && !dead;
    out.can_send_skating_input = can_skate && !dead;
    out.can_start_benchmark_timing = can_time && !dead;
    out.must_stop_inputs = must_stop;
    out.process_dead = dead;
    out.edram_capacity_bytes = residency_.capacity();
    out.edram_used_bytes = residency_.used();
    out.edram_peak_bytes = residency_.peak_used();
    out.violations = violations_;
    return out;
}

}  // namespace div5::backend
