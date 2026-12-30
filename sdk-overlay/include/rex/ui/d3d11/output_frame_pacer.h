// SPDX-License-Identifier: MIT
#pragma once

#include <chrono>
#include <cstdint>

namespace rex::ui::d3d11 {

// Nonblocking admission control for host paints. Call from the serialized
// presenter paint path only. The caller supplies a monotonic clock so the
// timing policy can be tested without a GPU, sleep, or wall-clock changes.
class OutputFramePacer {
 public:
  using Time = std::chrono::nanoseconds;
  static constexpr int32_t kMaxFps = 240;

  void Reset() noexcept { fps_ = 0; }

  bool Admit(int32_t fps, Time now) noexcept {
    if (fps <= 0 || fps > kMaxFps) {
      Reset();
      return true;
    }
    // Truncation is less than one nanosecond per frame, even at custom rates.
    const Time period(1000000000LL / fps);
    if (fps_ != fps || now < last_clock_) {
      fps_ = fps;
      last_clock_ = now;
      next_ = now + period;
      return true;
    }
    last_clock_ = now;
    if (now < next_) return false;

    // Advance from the previous phase, not from this late call. Skip elapsed
    // slots in O(1) and never issue catch-up frames. Rebase if the next slot
    // would be closer than half a period (e.g. after a stall).
    next_ = now + period - (now - next_) % period;
    if (next_ - now < period / 2) next_ = now + period;
    return true;
  }

 private:
  int32_t fps_ = 0;
  Time last_clock_{};
  Time next_{};
};

}  // namespace rex::ui::d3d11
