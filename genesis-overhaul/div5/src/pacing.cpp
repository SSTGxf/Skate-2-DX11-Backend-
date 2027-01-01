#include "div5/pacing.hpp"

#include <algorithm>
#include <cmath>

namespace div5::pacing {

const char* evidence_name(Evidence e) {
    switch (e) {
        case Evidence::Target: return "TARGET";
        case Evidence::Historical: return "HISTORICAL";
        case Evidence::Synthetic: return "SYNTHETIC";
        case Evidence::PhysicalMeasured: return "PHYSICAL_MEASURED";
        case Evidence::Unknown: return "UNKNOWN";
    }
    return "UNKNOWN";
}

FpsClassification classify_fps(std::optional<double> synthetic_measured_fps) {
    FpsClassification c;
    c.target_guest_fps = {60.0, Evidence::Target,
                          "60 guest FPS is a target, not a result"};
    c.historical_pilot = {46.244, Evidence::Historical,
                          "pilot figure supplied from history; not reproduced "
                          "by this offline work"};
    if (synthetic_measured_fps) {
        c.measured = ClassifiedValue{*synthetic_measured_fps,
                                     Evidence::Synthetic,
                                     "injected synthetic clock only"};
    }
    return c;
}

FramePacer::FramePacer(double target_fps, std::uint32_t max_late_intervals)
    : target_fps_(target_fps > 0 ? target_fps : 60.0),
      interval_ns_(static_cast<std::uint64_t>(
          std::llround(1'000'000'000.0 / target_fps_))),
      max_late_intervals_(max_late_intervals ? max_late_intervals : 1) {}

FramePacer::Decision FramePacer::acquire(std::uint64_t now_ns) {
    Decision d;
    d.frame_index = frame_index_++;
    if (!started_) {
        started_ = true;
        d.slot_ns = now_ns;
        next_slot_ns_ = now_ns + interval_ns_;
        return d;
    }
    std::uint64_t slot = next_slot_ns_;
    if (now_ns > slot) {
        d.lateness_ns = static_cast<std::int64_t>(now_ns - slot);
        d.missed_deadline =
            static_cast<std::uint64_t>(d.lateness_ns) > interval_ns_ / 2;
        if (d.missed_deadline) missed_++;
        std::uint64_t max_late = interval_ns_ * max_late_intervals_;
        if (static_cast<std::uint64_t>(d.lateness_ns) > max_late) {
            // Too far behind: resync instead of bursting catch-up frames.
            d.resynced = true;
            resyncs_++;
            slot = now_ns;
        } else {
            slot = now_ns;  // Present immediately; keep phase from old slot.
            next_slot_ns_ = next_slot_ns_ + interval_ns_;
            if (next_slot_ns_ <= now_ns) next_slot_ns_ = now_ns + interval_ns_;
            d.slot_ns = slot;
            return d;
        }
    }
    d.slot_ns = slot;
    d.wait_ns = slot > now_ns ? slot - now_ns : 0;
    total_wait_ns_ += d.wait_ns;
    next_slot_ns_ = slot + interval_ns_;
    return d;
}

void FramePacer::reset() {
    started_ = false;
    next_slot_ns_ = 0;
    frame_index_ = 0;
    missed_ = 0;
    resyncs_ = 0;
    total_wait_ns_ = 0;
    last_present_ns_.reset();
    ema_interval_ns_.reset();
    max_jitter_ns_ = 0;
}

bool FramePacer::record_present(std::uint64_t now_ns) {
    if (last_present_ns_) {
        if (now_ns <= *last_present_ns_) return false;
        std::uint64_t delta = now_ns - *last_present_ns_;
        std::uint64_t jitter = delta > interval_ns_
                                   ? delta - interval_ns_
                                   : interval_ns_ - delta;
        max_jitter_ns_ = std::max(max_jitter_ns_, jitter);
        if (!ema_interval_ns_)
            ema_interval_ns_ = static_cast<double>(delta);
        else
            ema_interval_ns_ = *ema_interval_ns_ * 0.9 + delta * 0.1;
    }
    last_present_ns_ = now_ns;
    return true;
}

std::optional<double> FramePacer::measured_fps_ema() const {
    if (!ema_interval_ns_ || *ema_interval_ns_ <= 0) return std::nullopt;
    return 1'000'000'000.0 / *ema_interval_ns_;
}

}  // namespace div5::pacing
