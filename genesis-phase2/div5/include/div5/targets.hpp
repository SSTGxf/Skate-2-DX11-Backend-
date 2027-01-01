#pragma once
// Genesis Phase II Division V: frame-rate targets are 60/30/20 only.
// Any other target is rejected, never clamped or guessed. A target is
// TARGET evidence, never a result (see pacing::classify_fps).
#include <cstdint>
#include <optional>
#include <string>

namespace div5::targets {

inline constexpr int kAllowedTargetFps[] = {60, 30, 20};

bool is_allowed_target_fps(int fps);
std::optional<int> parse_target_fps(const std::string& text);
// Exact pacing interval for an allowed target; nullopt otherwise.
std::optional<std::uint64_t> interval_ns_for_target(int fps);

}  // namespace div5::targets
