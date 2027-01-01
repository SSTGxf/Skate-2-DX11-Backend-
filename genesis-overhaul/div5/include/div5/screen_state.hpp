#pragma once
// Screen-state benchmark validator.
//
// Encodes the rule learned from the stopped Momentum Skate 2 campaign:
// Catalyst-style gameplay benchmarking must be screen-aware. It must
// recognize Press START, the main menu with Continue Career highlighted,
// loading, and confirmed gameplay before skating inputs or timing, and it
// must detect game death and stop inputs at once. Blind timed inputs are
// invalid, and a manual gameplay screenshot is not validation.
//
// This validator consumes observations; it does not launch Skate, capture a
// screen, or send input. Seth's stop on Skate launch/physical tests stands.
#include <cstdint>
#include <string>
#include <vector>

namespace div5::screen {

enum class ScreenState {
    Unknown,
    PressStart,
    MainMenu,
    ContinueCareerHighlighted,
    Loading,
    Gameplay,
    Exited,
    Error,
};
const char* state_name(ScreenState s);

enum class EvidenceSource {
    AutomatedVision,
    GameLog,
    ProcessMonitor,
    ManualScreenshot,  // Human evidence; never confirms gameplay for gating.
    BlindTimer,        // No screen evidence at all; always rejected.
    UnknownSource,
};

struct Observation {
    std::int64_t t_ms = 0;
    ScreenState state = ScreenState::Unknown;
    double confidence = 0.0;  // 0..1, from the recognizer.
    EvidenceSource source = EvidenceSource::UnknownSource;
    bool process_alive = true;
    std::string highlighted_item;  // e.g. "Continue Career" when known.
};

struct ValidatorConfig {
    double min_confidence = 0.85;
    // Consecutive automated Gameplay observations (distinct timestamps)
    // required before skating input / benchmark timing is allowed.
    std::uint32_t gameplay_confirmations_required = 3;
    // Observations older than this are stale: state decays to Unknown.
    std::int64_t stale_ms = 2000;
};

class ScreenStateValidator {
public:
    explicit ScreenStateValidator(ValidatorConfig cfg = {});

    // Returns true if the observation was accepted as gating evidence.
    // Manual screenshots and blind-timer claims are recorded as seen but
    // never accepted; low-confidence claims decay the state to Unknown
    // (unknown stays unknown, it is never guessed into a known state).
    bool observe(const Observation& obs);

    ScreenState state_at(std::int64_t now_ms) const;
    bool process_dead() const { return dead_; }
    std::uint32_t gameplay_confirmations() const { return gameplay_streak_; }
    bool saw_manual_screenshot() const { return saw_manual_; }
    const std::string& last_rejection() const { return last_rejection_; }

    // Navigation input (menu movement / select) is allowed only on a fresh,
    // recognized menu screen.
    bool can_send_navigation_input(std::int64_t now_ms) const;
    // Skating input and benchmark timing require confirmed gameplay.
    bool can_send_skating_input(std::int64_t now_ms) const;
    bool can_start_benchmark_timing(std::int64_t now_ms) const;
    // True when inputs must stop immediately: process dead, error, or the
    // screen state is no longer known/fresh while a benchmark was running.
    bool must_stop_inputs(std::int64_t now_ms) const;

    void reset();

private:
    ValidatorConfig cfg_;
    ScreenState state_ = ScreenState::Unknown;
    std::int64_t last_accepted_ms_ = 0;
    bool have_observation_ = false;
    bool dead_ = false;
    bool saw_manual_ = false;
    std::uint32_t gameplay_streak_ = 0;
    std::int64_t last_gameplay_ms_ = -1;
    std::string last_rejection_;
};

enum class InputKind { Navigation, Skating, BenchmarkStart, BenchmarkStop };

struct InputEvent {
    std::int64_t t_ms = 0;
    InputKind kind = InputKind::Navigation;
};

struct TraceVerdict {
    bool valid = false;
    bool benchmark_timing_valid = false;
    std::vector<std::string> violations;
};

// Replay a recorded trace (observations + inputs) and judge it. A trace is
// valid only if every input was gated by a fresh recognized screen state,
// timing started only after confirmed gameplay, and no input followed game
// death. Violations are named, e.g. "skating_before_gameplay@1200ms".
TraceVerdict validate_trace(const std::vector<Observation>& observations,
                            const std::vector<InputEvent>& inputs,
                            ValidatorConfig cfg = {});

}  // namespace div5::screen
