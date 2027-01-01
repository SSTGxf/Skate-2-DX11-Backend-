#include "div5/screen_state.hpp"

#include <algorithm>

namespace div5::screen {

const char* state_name(ScreenState s) {
    switch (s) {
        case ScreenState::Unknown: return "Unknown";
        case ScreenState::PressStart: return "PressStart";
        case ScreenState::MainMenu: return "MainMenu";
        case ScreenState::ContinueCareerHighlighted:
            return "ContinueCareerHighlighted";
        case ScreenState::Loading: return "Loading";
        case ScreenState::Gameplay: return "Gameplay";
        case ScreenState::Exited: return "Exited";
        case ScreenState::Error: return "Error";
    }
    return "Unknown";
}

namespace {

// Legal screen flow. Unknown may be entered from anywhere (recognition
// lost) and may recover to a menu/loading screen, but Gameplay is only
// reachable from Loading or by re-confirming Gameplay itself: a benchmark
// may not jump straight from an unknown screen into "gameplay".
bool transition_allowed(ScreenState from, ScreenState to) {
    if (to == ScreenState::Unknown || to == ScreenState::Exited ||
        to == ScreenState::Error)
        return true;
    if (from == to) return true;
    switch (from) {
        case ScreenState::Unknown:
            return to == ScreenState::PressStart ||
                   to == ScreenState::MainMenu ||
                   to == ScreenState::ContinueCareerHighlighted ||
                   to == ScreenState::Loading;
        case ScreenState::PressStart:
            return to == ScreenState::MainMenu ||
                   to == ScreenState::ContinueCareerHighlighted;
        case ScreenState::MainMenu:
            return to == ScreenState::ContinueCareerHighlighted ||
                   to == ScreenState::Loading ||
                   to == ScreenState::PressStart;
        case ScreenState::ContinueCareerHighlighted:
            return to == ScreenState::MainMenu || to == ScreenState::Loading;
        case ScreenState::Loading:
            return to == ScreenState::Gameplay || to == ScreenState::MainMenu ||
                   to == ScreenState::ContinueCareerHighlighted;
        case ScreenState::Gameplay:
            return to == ScreenState::Loading || to == ScreenState::MainMenu;
        case ScreenState::Exited:
            return false;  // Terminal until reset().
        case ScreenState::Error:
            return to == ScreenState::PressStart;
    }
    return false;
}

bool automated(EvidenceSource s) {
    return s == EvidenceSource::AutomatedVision ||
           s == EvidenceSource::GameLog ||
           s == EvidenceSource::ProcessMonitor;
}

}  // namespace

ScreenStateValidator::ScreenStateValidator(ValidatorConfig cfg) : cfg_(cfg) {}

void ScreenStateValidator::reset() { *this = ScreenStateValidator(cfg_); }

bool ScreenStateValidator::observe(const Observation& obs) {
    if (!obs.process_alive || obs.state == ScreenState::Exited) {
        // Death wins over every other claim, whatever the source.
        dead_ = true;
        state_ = ScreenState::Exited;
        gameplay_streak_ = 0;
        last_accepted_ms_ = obs.t_ms;
        have_observation_ = true;
        return true;
    }
    if (dead_) {
        last_rejection_ = "observation_after_death";
        return false;
    }
    if (obs.source == EvidenceSource::ManualScreenshot) {
        saw_manual_ = true;
        last_rejection_ = "manual_screenshot_not_validation";
        return false;
    }
    if (obs.source == EvidenceSource::BlindTimer ||
        obs.source == EvidenceSource::UnknownSource) {
        last_rejection_ = "no_screen_evidence";
        return false;
    }
    if (!automated(obs.source)) {
        last_rejection_ = "untrusted_source";
        return false;
    }
    if (obs.confidence < cfg_.min_confidence) {
        // Unknown stays unknown: a weak claim erases, never invents, state.
        state_ = ScreenState::Unknown;
        gameplay_streak_ = 0;
        last_accepted_ms_ = obs.t_ms;
        have_observation_ = true;
        last_rejection_ = "low_confidence";
        return false;
    }
    // A Continue Career claim must actually name the highlighted item when
    // the recognizer reports one; a different highlight is just MainMenu.
    ScreenState claimed = obs.state;
    if (claimed == ScreenState::ContinueCareerHighlighted &&
        !obs.highlighted_item.empty() &&
        obs.highlighted_item != "Continue Career") {
        claimed = ScreenState::MainMenu;
    }
    if (!transition_allowed(state_, claimed)) {
        last_rejection_ = std::string("invalid_transition:") +
                          state_name(state_) + "->" + state_name(claimed);
        state_ = ScreenState::Unknown;
        gameplay_streak_ = 0;
        last_accepted_ms_ = obs.t_ms;
        have_observation_ = true;
        return false;
    }
    if (claimed == ScreenState::Gameplay) {
        if (obs.t_ms != last_gameplay_ms_) {
            gameplay_streak_++;
            last_gameplay_ms_ = obs.t_ms;
        }
    } else {
        gameplay_streak_ = 0;
        last_gameplay_ms_ = -1;
    }
    state_ = claimed;
    last_accepted_ms_ = obs.t_ms;
    have_observation_ = true;
    last_rejection_.clear();
    return true;
}

ScreenState ScreenStateValidator::state_at(std::int64_t now_ms) const {
    if (dead_) return ScreenState::Exited;
    if (!have_observation_) return ScreenState::Unknown;
    if (now_ms - last_accepted_ms_ > cfg_.stale_ms)
        return ScreenState::Unknown;
    return state_;
}

bool ScreenStateValidator::can_send_navigation_input(std::int64_t now_ms) const {
    ScreenState s = state_at(now_ms);
    return s == ScreenState::PressStart || s == ScreenState::MainMenu ||
           s == ScreenState::ContinueCareerHighlighted;
}

bool ScreenStateValidator::can_send_skating_input(std::int64_t now_ms) const {
    return state_at(now_ms) == ScreenState::Gameplay &&
           gameplay_streak_ >= cfg_.gameplay_confirmations_required;
}

bool ScreenStateValidator::can_start_benchmark_timing(
    std::int64_t now_ms) const {
    return can_send_skating_input(now_ms);
}

bool ScreenStateValidator::must_stop_inputs(std::int64_t now_ms) const {
    ScreenState s = state_at(now_ms);
    return dead_ || s == ScreenState::Exited || s == ScreenState::Error ||
           s == ScreenState::Unknown;
}

TraceVerdict validate_trace(const std::vector<Observation>& observations,
                            const std::vector<InputEvent>& inputs,
                            ValidatorConfig cfg) {
    TraceVerdict verdict;
    ScreenStateValidator v(cfg);
    std::vector<Observation> obs = observations;
    std::vector<InputEvent> in = inputs;
    std::sort(obs.begin(), obs.end(),
              [](const Observation& a, const Observation& b) {
                  return a.t_ms < b.t_ms;
              });
    std::sort(in.begin(), in.end(), [](const InputEvent& a, const InputEvent& b) {
        return a.t_ms < b.t_ms;
    });

    bool timing_started = false;
    bool timing_clean = true;
    std::size_t oi = 0;
    auto at = [](const char* what, std::int64_t t) {
        return std::string(what) + "@" + std::to_string(t) + "ms";
    };
    for (const InputEvent& e : in) {
        while (oi < obs.size() && obs[oi].t_ms <= e.t_ms) {
            v.observe(obs[oi]);
            ++oi;
        }
        if (v.process_dead() && e.kind != InputKind::BenchmarkStop) {
            verdict.violations.push_back(at("input_after_death", e.t_ms));
            if (timing_started) timing_clean = false;
            continue;
        }
        switch (e.kind) {
            case InputKind::Navigation:
                if (!v.can_send_navigation_input(e.t_ms))
                    verdict.violations.push_back(
                        at("blind_navigation_input", e.t_ms));
                break;
            case InputKind::Skating:
                if (!v.can_send_skating_input(e.t_ms)) {
                    verdict.violations.push_back(
                        at("skating_before_gameplay", e.t_ms));
                    if (timing_started) timing_clean = false;
                }
                break;
            case InputKind::BenchmarkStart:
                if (!v.can_start_benchmark_timing(e.t_ms)) {
                    verdict.violations.push_back(
                        at("timing_before_gameplay", e.t_ms));
                    if (v.saw_manual_screenshot())
                        verdict.violations.push_back(
                            at("manual_screenshot_as_proof", e.t_ms));
                    timing_clean = false;
                }
                timing_started = true;
                break;
            case InputKind::BenchmarkStop:
                break;
        }
    }
    while (oi < obs.size()) v.observe(obs[oi++]);

    verdict.benchmark_timing_valid = timing_started && timing_clean &&
                                     verdict.violations.empty();
    verdict.valid = verdict.violations.empty();
    return verdict;
}

}  // namespace div5::screen
