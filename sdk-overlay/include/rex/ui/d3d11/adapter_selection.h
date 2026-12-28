/**
 * @file        rex/ui/d3d11/adapter_selection.h
 * @brief       Choice of the GPU for the Direct3D 11 backend, without DXGI so it can be tested.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rex::ui::d3d11 {

struct AdapterCandidate {
  std::string name;
  bool is_software = false;
};

// Candidates are in the EnumAdapters1 order, `high_performance_order` has their
// indices from the fastest, and is empty if the OS doesn't provide it.
// A name is a strict request, and has priority over everything else. Then goes
// index >= 0 (that adapter, strictly), -2 (software), -1 (any physical).
inline std::optional<size_t> SelectAdapter(const std::vector<AdapterCandidate>& candidates,
                                           const std::vector<size_t>& high_performance_order,
                                           std::string_view name_part, int32_t index,
                                           const std::function<bool(size_t)>& is_supported) {
  auto lower = [](std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    return result;
  };
  if (!name_part.empty()) {
    const std::string wanted = lower(name_part);
    for (size_t i = 0; i < candidates.size(); ++i) {
      if (lower(candidates[i].name).find(wanted) != std::string::npos && is_supported(i)) {
        return i;
      }
    }
    return std::nullopt;
  }
  if (index >= 0) {
    return size_t(index) < candidates.size() && is_supported(size_t(index))
               ? std::optional<size_t>(size_t(index))
               : std::nullopt;
  }
  const bool want_software = index == -2;
  if (!want_software) {
    for (size_t i : high_performance_order) {
      if (i < candidates.size() && !candidates[i].is_software && is_supported(i)) {
        return i;
      }
    }
  }
  for (size_t i = 0; i < candidates.size(); ++i) {
    if (candidates[i].is_software == want_software && is_supported(i)) {
      return i;
    }
  }
  return std::nullopt;
}

}  // namespace rex::ui::d3d11
