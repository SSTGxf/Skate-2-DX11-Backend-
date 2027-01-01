#pragma once
// Overlay state shared by the backend tool (producer) and the overlay
// tool (renderer). This is the integration seam a real backend/overlay
// pair exchanges: one JSON object per frame. Unknown or missing fields
// stay Unknown/absent on parse; nothing is guessed into a known state,
// and a target FPS outside 60/30/20 makes the state invalid.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "div5/discord_presence.hpp"
#include "div5/screen_state.hpp"

namespace div5::overlay {

struct OverlayState {
    bool valid = false;  // False until a target in {60,30,20} is set.
    std::uint64_t frame_index = 0;
    int target_fps = 0;  // TARGET evidence, never a result.
    // Synthetic-clock measurement only; absent means NOT MEASURED.
    std::optional<double> synthetic_measured_fps;
    screen::ScreenState screen_state = screen::ScreenState::Unknown;
    bool can_send_navigation_input = false;
    bool can_send_skating_input = false;
    bool can_start_benchmark_timing = false;
    bool must_stop_inputs = true;
    bool process_dead = false;
    std::uint64_t edram_capacity_bytes = 0;
    std::uint64_t edram_used_bytes = 0;
    std::uint64_t edram_peak_bytes = 0;
    std::size_t dirty_tiles = 0;
    std::size_t resolve_batches = 0;
    std::size_t deferred_tiles = 0;
    std::uint64_t resolve_bytes_planned = 0;
    std::uint64_t resolve_bytes_deferred = 0;
    std::uint64_t missed_deadlines = 0;
    std::uint64_t pacing_resyncs = 0;
    std::vector<std::string> violations;
};

std::string to_json(const OverlayState& s);
// Parses only the format to_json emits. Malformed input, an unknown
// screen name, or a target outside 60/30/20 yields valid=false and
// screen Unknown; fields are never invented.
OverlayState from_json(const std::string& json);

// Text overlay rendering. Discord presence is shown as-is: Unknown
// stays Unknown, and presence is never benchmark evidence.
std::string render_text_overlay(const OverlayState& s,
                                const discord::PresenceState* presence);

}  // namespace div5::overlay
