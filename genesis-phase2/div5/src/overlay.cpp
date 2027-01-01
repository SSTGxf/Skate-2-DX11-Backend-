#include "div5/overlay.hpp"

#include <cstdio>
#include <cstdlib>

#include "div5/targets.hpp"

namespace div5::overlay {
namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (c == '\n') { out += "\\n"; continue; }
        out += c;
    }
    return out;
}

// Minimal readers for exactly the format to_json emits. Anything that
// does not parse cleanly is absent, never guessed.
std::optional<std::string> find_string(const std::string& j,
                                       const std::string& key) {
    std::string needle = "\"" + key + "\":\"";
    std::size_t at = j.find(needle);
    if (at == std::string::npos) return std::nullopt;
    at += needle.size();
    std::string out;
    for (std::size_t i = at; i < j.size(); ++i) {
        if (j[i] == '\\' && i + 1 < j.size()) { out += j[++i]; continue; }
        if (j[i] == '"') return out;
        out += j[i];
    }
    return std::nullopt;
}

std::optional<double> find_number(const std::string& j,
                                  const std::string& key) {
    std::string needle = "\"" + key + "\":";
    std::size_t at = j.find(needle);
    if (at == std::string::npos) return std::nullopt;
    at += needle.size();
    if (j.compare(at, 4, "null") == 0) return std::nullopt;
    const char* begin = j.c_str() + at;
    char* end = nullptr;
    double v = std::strtod(begin, &end);
    if (end == begin) return std::nullopt;
    return v;
}

std::optional<bool> find_bool(const std::string& j, const std::string& key) {
    std::string needle = "\"" + key + "\":";
    std::size_t at = j.find(needle);
    if (at == std::string::npos) return std::nullopt;
    at += needle.size();
    if (j.compare(at, 4, "true") == 0) return true;
    if (j.compare(at, 5, "false") == 0) return false;
    return std::nullopt;
}

std::uint64_t num_u64(const std::string& j, const std::string& key) {
    auto v = find_number(j, key);
    return v && *v > 0 ? static_cast<std::uint64_t>(*v) : 0;
}

screen::ScreenState screen_from_name(const std::string& name) {
    using screen::ScreenState;
    if (name == "PressStart") return ScreenState::PressStart;
    if (name == "MainMenu") return ScreenState::MainMenu;
    if (name == "ContinueCareerHighlighted")
        return ScreenState::ContinueCareerHighlighted;
    if (name == "Loading") return ScreenState::Loading;
    if (name == "Gameplay") return ScreenState::Gameplay;
    if (name == "Exited") return ScreenState::Exited;
    if (name == "Error") return ScreenState::Error;
    return ScreenState::Unknown;  // Unknown stays unknown.
}

const char* yes_no(bool b) { return b ? "yes" : "no"; }

}  // namespace

std::string to_json(const OverlayState& s) {
    char buf[1024];
    std::string measured = "null";
    if (s.synthetic_measured_fps) {
        std::snprintf(buf, sizeof(buf), "%.3f", *s.synthetic_measured_fps);
        measured = buf;
    }
    std::snprintf(
        buf, sizeof(buf),
        "{\"valid\":%s,\"frame_index\":%llu,\"target_fps\":%d,"
        "\"target_evidence\":\"TARGET\",\"synthetic_measured_fps\":%s,"
        "\"screen_state\":\"%s\",\"can_send_navigation_input\":%s,"
        "\"can_send_skating_input\":%s,\"can_start_benchmark_timing\":%s,"
        "\"must_stop_inputs\":%s,\"process_dead\":%s,"
        "\"edram_capacity_bytes\":%llu,\"edram_used_bytes\":%llu,"
        "\"edram_peak_bytes\":%llu,\"dirty_tiles\":%zu,"
        "\"resolve_batches\":%zu,\"deferred_tiles\":%zu,"
        "\"resolve_bytes_planned\":%llu,\"resolve_bytes_deferred\":%llu,"
        "\"missed_deadlines\":%llu,\"pacing_resyncs\":%llu,"
        "\"violations\":[",
        s.valid ? "true" : "false",
        (unsigned long long)s.frame_index, s.target_fps, measured.c_str(),
        screen::state_name(s.screen_state),
        s.can_send_navigation_input ? "true" : "false",
        s.can_send_skating_input ? "true" : "false",
        s.can_start_benchmark_timing ? "true" : "false",
        s.must_stop_inputs ? "true" : "false",
        s.process_dead ? "true" : "false",
        (unsigned long long)s.edram_capacity_bytes,
        (unsigned long long)s.edram_used_bytes,
        (unsigned long long)s.edram_peak_bytes, s.dirty_tiles,
        s.resolve_batches, s.deferred_tiles,
        (unsigned long long)s.resolve_bytes_planned,
        (unsigned long long)s.resolve_bytes_deferred,
        (unsigned long long)s.missed_deadlines,
        (unsigned long long)s.pacing_resyncs);
    std::string out = buf;
    for (std::size_t i = 0; i < s.violations.size(); ++i) {
        if (i) out += ",";
        out += "\"" + json_escape(s.violations[i]) + "\"";
    }
    out += "]}";
    return out;
}

OverlayState from_json(const std::string& json) {
    OverlayState s;
    if (json.empty() || json.front() != '{') return s;
    auto target = find_number(json, "target_fps");
    if (!target || !targets::is_allowed_target_fps(
                       static_cast<int>(*target))) {
        return s;  // Invalid target: valid=false, screen Unknown.
    }
    s.target_fps = static_cast<int>(*target);
    s.valid = find_bool(json, "valid").value_or(false);
    s.frame_index = num_u64(json, "frame_index");
    s.synthetic_measured_fps = find_number(json, "synthetic_measured_fps");
    s.screen_state = screen_from_name(
        find_string(json, "screen_state").value_or("Unknown"));
    s.can_send_navigation_input =
        find_bool(json, "can_send_navigation_input").value_or(false);
    s.can_send_skating_input =
        find_bool(json, "can_send_skating_input").value_or(false);
    s.can_start_benchmark_timing =
        find_bool(json, "can_start_benchmark_timing").value_or(false);
    s.must_stop_inputs = find_bool(json, "must_stop_inputs").value_or(true);
    s.process_dead = find_bool(json, "process_dead").value_or(false);
    s.edram_capacity_bytes = num_u64(json, "edram_capacity_bytes");
    s.edram_used_bytes = num_u64(json, "edram_used_bytes");
    s.edram_peak_bytes = num_u64(json, "edram_peak_bytes");
    s.dirty_tiles = static_cast<std::size_t>(num_u64(json, "dirty_tiles"));
    s.resolve_batches =
        static_cast<std::size_t>(num_u64(json, "resolve_batches"));
    s.deferred_tiles =
        static_cast<std::size_t>(num_u64(json, "deferred_tiles"));
    s.resolve_bytes_planned = num_u64(json, "resolve_bytes_planned");
    s.resolve_bytes_deferred = num_u64(json, "resolve_bytes_deferred");
    s.missed_deadlines = num_u64(json, "missed_deadlines");
    s.pacing_resyncs = num_u64(json, "pacing_resyncs");
    // Violations array: quoted strings after "violations":[.
    std::size_t at = json.find("\"violations\":[");
    if (at != std::string::npos) {
        at += 14;
        while (at < json.size() && json[at] != ']') {
            if (json[at] == '"') {
                std::string v;
                ++at;
                while (at < json.size() && json[at] != '"') {
                    if (json[at] == '\\' && at + 1 < json.size()) ++at;
                    v += json[at++];
                }
                s.violations.push_back(v);
            }
            ++at;
        }
    }
    if (s.process_dead) {
        s.can_send_navigation_input = false;
        s.can_send_skating_input = false;
        s.can_start_benchmark_timing = false;
        s.must_stop_inputs = true;
    }
    return s;
}

std::string render_text_overlay(const OverlayState& s,
                                const discord::PresenceState* presence) {
    char line[512];
    std::string out;
    out += "+-- Division V overlay (synthetic) ------------------+\n";
    if (!s.valid) {
        out += "| state: INVALID/UNKNOWN (no 60/30/20 target)      |\n";
    } else {
        std::snprintf(line, sizeof(line),
                      "| frame %llu  target %d FPS [TARGET, not a result]\n",
                      (unsigned long long)s.frame_index, s.target_fps);
        out += line;
        if (s.synthetic_measured_fps) {
            std::snprintf(line, sizeof(line),
                          "| synthetic measured %.3f FPS [SYNTHETIC clock]\n",
                          *s.synthetic_measured_fps);
        } else {
            std::snprintf(line, sizeof(line),
                          "| measured FPS: NOT MEASURED\n");
        }
        out += line;
        std::snprintf(line, sizeof(line),
                      "| screen %s  navigate %s  skate %s  timing %s  stop %s\n",
                      screen::state_name(s.screen_state),
                      yes_no(s.can_send_navigation_input),
                      yes_no(s.can_send_skating_input),
                      yes_no(s.can_start_benchmark_timing),
                      yes_no(s.must_stop_inputs));
        out += line;
        std::snprintf(
            line, sizeof(line),
            "| EDRAM used %.2f/%.2f MiB peak %.2f  dirty %zu tiles\n",
            s.edram_used_bytes / 1048576.0,
            s.edram_capacity_bytes / 1048576.0,
            s.edram_peak_bytes / 1048576.0, s.dirty_tiles);
        out += line;
        std::snprintf(line, sizeof(line),
                      "| resolve planned %llu B in %zu batches, deferred "
                      "%zu tiles (%llu B)\n",
                      (unsigned long long)s.resolve_bytes_planned,
                      s.resolve_batches, s.deferred_tiles,
                      (unsigned long long)s.resolve_bytes_deferred);
        out += line;
        std::snprintf(line, sizeof(line),
                      "| pacing missed %llu  resyncs %llu  violations %zu\n",
                      (unsigned long long)s.missed_deadlines,
                      (unsigned long long)s.pacing_resyncs,
                      s.violations.size());
        out += line;
        for (const auto& v : s.violations) out += "|   violation: " + v + "\n";
    }
    if (presence) {
        std::snprintf(line, sizeof(line),
                      "| Discord connection %s activity %s recognized %s\n",
                      discord::connection_name(presence->connection),
                      discord::activity_name(presence->activity.kind),
                      yes_no(presence->recognized));
        out += line;
        out += "| Discord presence is never benchmark evidence\n";
    } else {
        out += "| Discord connection Unknown (no feed; unknown stays "
               "unknown)\n";
    }
    out += "+----------------------------------------------------+\n";
    return out;
}

}  // namespace div5::overlay
