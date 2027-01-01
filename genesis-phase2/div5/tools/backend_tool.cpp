// Division V backend tool (Genesis Phase II). Drives the integrated
// EDRAM + pacing + screen-validation engine with a synthetic frame
// scenario and emits one overlay-state JSON object per frame (the
// overlay tool renders it). No game launch, no capture, no input
// injection. Targets are 60/30/20 only; anything else exits nonzero.
//
// Usage: div5_backend [--target 60|30|20] [--scenario clean|
//        menu-violation|death] [--frames N]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "div5/backend.hpp"
#include "div5/overlay.hpp"
#include "div5/targets.hpp"

namespace {

div5::screen::Observation obs(std::int64_t t, div5::screen::ScreenState s,
                              const char* highlight = "") {
    div5::screen::Observation o;
    o.t_ms = t;
    o.state = s;
    o.confidence = 0.97;
    o.source = div5::screen::EvidenceSource::AutomatedVision;
    o.process_alive = true;
    o.highlighted_item = highlight;
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    int target = 60;
    std::string scenario = "clean";
    int frames = 12;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--target") == 0) {
            auto parsed = div5::targets::parse_target_fps(argv[i + 1]);
            if (!parsed) {
                std::fprintf(stderr,
                             "error: target must be 60, 30, or 20\n");
                return 2;
            }
            target = *parsed;
        } else if (std::strcmp(argv[i], "--scenario") == 0) {
            scenario = argv[i + 1];
        } else if (std::strcmp(argv[i], "--frames") == 0) {
            frames = std::atoi(argv[i + 1]);
        } else {
            std::fprintf(stderr, "error: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    if (scenario != "clean" && scenario != "menu-violation" &&
        scenario != "death") {
        std::fprintf(stderr, "error: unknown scenario %s\n",
                     scenario.c_str());
        return 2;
    }
    if (frames < 1) frames = 1;

    div5::backend::BackendConfig cfg;
    cfg.target_fps = target;
    div5::backend::BackendEngine engine(cfg);
    if (!engine.valid()) {
        std::fprintf(stderr, "error: %s\n", engine.error().c_str());
        return 2;
    }

    const std::uint64_t interval_ns =
        *div5::targets::interval_ns_for_target(target);
    using div5::screen::ScreenState;
    for (int f = 0; f < frames; ++f) {
        div5::backend::FrameInput in;
        in.t_ms = f * 100;
        in.present_ns = static_cast<std::uint64_t>(f) * interval_ns;
        in.dirty_rects.push_back({0, 0, 1280, 360, 5});
        in.dirty_rects.push_back({0, 360, 640, 360, 1});
        // Synthetic screen script: menu flow, then confirmed gameplay.
        if (f == 0) in.observation = obs(in.t_ms, ScreenState::PressStart);
        else if (f == 1) {
            in.observation = obs(in.t_ms, ScreenState::MainMenu);
            in.attempt_navigation_input = true;
            if (scenario == "menu-violation") {
                in.attempt_skating_input = true;
                in.attempt_benchmark_timing = true;
            }
        } else if (f == 2) {
            in.observation = obs(in.t_ms,
                                 ScreenState::ContinueCareerHighlighted,
                                 "Continue Career");
            in.attempt_navigation_input = true;
        } else if (f == 3) {
            in.observation = obs(in.t_ms, ScreenState::Loading);
        } else if (scenario == "death" && f == frames - 1) {
            auto dead = obs(in.t_ms, ScreenState::Exited);
            dead.process_alive = false;
            in.observation = dead;
            in.attempt_skating_input = true;  // Must be judged a violation.
        } else {
            in.observation = obs(in.t_ms, ScreenState::Gameplay);
            // Skating/timing attempted only once gameplay can confirm
            // (3 consecutive observations: frames 4,5,6 -> attempt at 6+).
            if (f >= 6) {
                in.attempt_skating_input = true;
                in.attempt_benchmark_timing = true;
            }
        }
        auto state = engine.step(in);
        std::printf("%s\n", div5::overlay::to_json(state).c_str());
    }
    std::fprintf(stderr,
                 "backend: scenario=%s target=%d [TARGET] frames=%d "
                 "violations=%zu timing_valid=%s [SYNTHETIC]\n",
                 scenario.c_str(), target, frames,
                 engine.violations().size(),
                 engine.benchmark_timing_valid() ? "yes" : "no");
    return engine.violations().empty() ? 0 : 1;
}
