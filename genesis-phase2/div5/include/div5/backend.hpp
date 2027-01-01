#pragma once
// Backend engine: the Phase I EDRAM model, frame pacer, and screen-state
// validator integrated behind one per-frame step that a backend tool
// drives and an overlay tool renders. Synthetic inputs only in this
// phase: no game launch, no capture, no input injection, no sockets.
// Benchmark timing and skating input are gated on confirmed gameplay;
// game death stops inputs immediately. Targets are 60/30/20 only.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "div5/edram.hpp"
#include "div5/overlay.hpp"
#include "div5/pacing.hpp"
#include "div5/screen_state.hpp"

namespace div5::backend {

struct BackendConfig {
    int target_fps = 60;  // Must be 60, 30, or 20; otherwise invalid.
    std::uint32_t width = 1280;
    std::uint32_t height = 720;
    std::uint32_t tile_width = 128;
    std::uint32_t tile_height = 128;
    // Per-frame EDRAM resolve byte budget (a budget, not a result).
    std::uint64_t resolve_budget_bytes = 1024 * 1024;
    screen::ValidatorConfig validator{};
};

struct DirtyRect {
    std::int64_t x = 0, y = 0, w = 0, h = 0;
    int priority = 0;
};

struct FrameInput {
    std::int64_t t_ms = 0;
    std::uint64_t present_ns = 0;  // Injected synthetic clock.
    std::optional<screen::Observation> observation;
    std::vector<DirtyRect> dirty_rects;
    // What the caller wants to do this frame; the engine judges it
    // against the screen gate and records named violations.
    bool attempt_navigation_input = false;
    bool attempt_skating_input = false;
    bool attempt_benchmark_timing = false;
};

class BackendEngine {
public:
    explicit BackendEngine(BackendConfig cfg);

    bool valid() const { return valid_; }
    const std::string& error() const { return error_; }
    int target_fps() const { return cfg_.target_fps; }

    // One synthetic frame: observation -> screen gate -> EDRAM dirty
    // tiles + resolve plan -> pacing slot -> overlay state. When the
    // validator says inputs must stop, no pacing slot is reserved for
    // benchmark purposes and attempted inputs become violations.
    overlay::OverlayState step(const FrameInput& in);

    const std::vector<std::string>& violations() const { return violations_; }
    bool benchmark_timing_valid() const {
        return timing_started_ && violations_.empty();
    }
    void reset();

private:
    BackendConfig cfg_;
    bool valid_ = false;
    std::string error_;
    edram::ResidencyBudget residency_;
    edram::DirtyTileTracker tiles_;
    pacing::FramePacer pacer_;
    screen::ScreenStateValidator validator_;
    std::uint64_t frame_index_ = 0;
    bool timing_started_ = false;
    std::vector<std::string> violations_;
};

// Integration seam for a real backend/overlay pair. A host backend
// supplies frame inputs; an overlay sink consumes overlay states. This
// phase ships synthetic implementations only (see tools/); wiring a
// live game backend through this seam needs Seth's go and is not done.
struct IFrameSource {
    virtual ~IFrameSource() = default;
    virtual std::optional<FrameInput> next_frame() = 0;
};
struct IOverlaySink {
    virtual ~IOverlaySink() = default;
    virtual void publish(const overlay::OverlayState& state) = 0;
};

}  // namespace div5::backend
