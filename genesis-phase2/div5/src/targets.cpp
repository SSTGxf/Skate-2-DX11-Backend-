#include "div5/targets.hpp"

namespace div5::targets {

bool is_allowed_target_fps(int fps) {
    for (int allowed : kAllowedTargetFps)
        if (fps == allowed) return true;
    return false;
}

std::optional<int> parse_target_fps(const std::string& text) {
    if (text.empty()) return std::nullopt;
    long value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + (c - '0');
        if (value > 100000) return std::nullopt;
    }
    int fps = static_cast<int>(value);
    if (!is_allowed_target_fps(fps)) return std::nullopt;
    return fps;
}

std::optional<std::uint64_t> interval_ns_for_target(int fps) {
    if (!is_allowed_target_fps(fps)) return std::nullopt;
    return 1000000000ull / static_cast<std::uint64_t>(fps);
}

}  // namespace div5::targets
