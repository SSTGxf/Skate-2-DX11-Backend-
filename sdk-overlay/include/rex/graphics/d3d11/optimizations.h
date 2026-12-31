/**
 * @file        graphics/d3d11/optimizations.h
 * @brief       Switches of the optional optimizations of the Direct3D 11 backend.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <rex/ui/d3d11/hardware_profile.h>

namespace rex::graphics::d3d11 {

// None of these change what's drawn, only how much work it takes. See the description of each
// in docs/D3D11_OPTIMIZATIONS.md of the title.
#define REX_D3D11_OPTIMIZATIONS(X) \
  X(clear)                         \
  X(overwrite)                     \
  X(lazy)                          \
  X(stencil)                       \
  X(known)                         \
  X(batching)                      \
  X(extent)                        \
  X(resolve)                       \
  X(shaders)                       \
  X(memory)                        \
  X(direct)                        \
  X(readahead)                     \
  X(cbuffers)                      \
  X(prewarm)                       \
  X(repeat)

// Experimental Momentum switches are opt-in via profile or their own names.
// Keep the meaning of the existing "all" preset stable for A/B testing.
#define REX_D3D11_MOMENTUM_OPTIMIZATIONS(X) \
  X(transfercache)                         \
  X(budgetaware)                           \
  X(trimtargets)                           \
  X(queryflush)                           \
  X(resident)                             \
  X(resolveconstants)                     \
  X(adaptiveupload) \
  X(residencybudget) \
  X(stagedupload) \
  X(lifetimeaudit) \
  X(selectiveresident)

struct Optimizations {
#define REX_X(name) bool name = false;
  REX_D3D11_OPTIMIZATIONS(REX_X)
  REX_D3D11_MOMENTUM_OPTIMIZATIONS(REX_X)
#undef REX_X

  // "none", "all", "v0.2", or names separated with commas. A name with a minus excludes what was
  // included before, such as "all,-lazy". Unknown names are returned.
  static Optimizations Parse(std::string_view text, std::string* unknown_out = nullptr,
                             ui::d3d11::HardwareProfile profile = ui::d3d11::HardwareProfile::kOff) {
    Optimizations optimizations;
    while (!text.empty()) {
      size_t length = std::min(text.find(','), text.size());
      std::string_view name = text.substr(0, length);
      text.remove_prefix(std::min(length + 1, text.size()));
      while (!name.empty() && name.front() == ' ') {
        name.remove_prefix(1);
      }
      while (!name.empty() && name.back() == ' ') {
        name.remove_suffix(1);
      }
      bool enable = true;
      if (!name.empty() && name.front() == '-') {
        enable = false;
        name.remove_prefix(1);
      }
      bool is_known = name.empty();
      if (name == "none") {
        optimizations = {};
        is_known = true;
      }
      if (name == "profile" || name == "overdrive" || name == "residency") {
        is_known = true;
        if (profile != ui::d3d11::HardwareProfile::kOff) {
#define REX_X(id) optimizations.id = enable;
          REX_D3D11_OPTIMIZATIONS(REX_X)
#undef REX_X
          optimizations.transfercache = optimizations.budgetaware = optimizations.queryflush = enable;
          if (name == "overdrive" || name == "residency") {
            optimizations.resident = optimizations.resolveconstants = optimizations.adaptiveupload = enable;
          }
          if (name == "residency") {
            optimizations.residencybudget = optimizations.stagedupload =
                optimizations.lifetimeaudit = optimizations.selectiveresident = enable;
            optimizations.trimtargets = enable;
          }
          if (profile == ui::d3d11::HardwareProfile::kGF110) {
            optimizations.trimtargets = enable;
          }
        }
      }
      // What there was in that version, to compare with it.
      if (name == "v0.2") {
        optimizations.clear = optimizations.overwrite = optimizations.lazy = optimizations.stencil =
            optimizations.known = optimizations.batching = optimizations.extent =
                optimizations.resolve = optimizations.shaders = optimizations.memory = enable;
        is_known = true;
      }
#define REX_X(id)                      \
  if (name == "all" || name == #id) {  \
    optimizations.id = enable;         \
    is_known = true;                   \
  }
      REX_D3D11_OPTIMIZATIONS(REX_X)
#undef REX_X
#define REX_X(id)                     \
  if (name == #id) {                  \
    optimizations.id = enable;        \
    is_known = true;                  \
  }
      REX_D3D11_MOMENTUM_OPTIMIZATIONS(REX_X)
#undef REX_X
      if (!is_known && unknown_out) {
        *unknown_out += unknown_out->empty() ? "" : ",";
        *unknown_out += name;
      }
    }
    return optimizations;
  }

  std::string ToString() const {
    std::string text;
#define REX_X(id)                    \
  if (id) {                          \
    text += text.empty() ? "" : ","; \
    text += #id;                     \
  }
    REX_D3D11_OPTIMIZATIONS(REX_X)
    REX_D3D11_MOMENTUM_OPTIMIZATIONS(REX_X)
#undef REX_X
    return text.empty() ? "none" : text;
  }
};

}  // namespace rex::graphics::d3d11
