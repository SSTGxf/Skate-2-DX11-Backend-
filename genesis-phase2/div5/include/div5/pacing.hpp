#pragma once
// Frame pacing limiter + evidence classification.
//
// Classification rule for the whole division: a target (e.g. 60 guest FPS)
// is TARGET evidence and is never a result. The 46.244 FPS pilot figure is
// HISTORICAL (supplied, not reproduced here). Numbers produced by these
// synthetic tests are SYNTHETIC. Nothing here is a physical measurement.
#include <cstdint>
#include <optional>
#include <string>

namespace div5::pacing {

enum class Evidence { Target, Historical, Synthetic, PhysicalMeasured, Unknown };

const char* evidence_name(Evidence e);

struct ClassifiedValue {
    double value = 0.0;
    Evidence evidence = Evidence::Unknown;
    std::string note;
    // A target or an unknown is not a result and must not be reported as one.
    bool is_result() const {
        return evidence == Evidence::Historical ||
               evidence == Evidence::Synthetic ||
               evidence == Evidence::PhysicalMeasured;
    }
};

// The division's headline figures, classified. measured_synthetic_fps is
// only ever filled from an injected synthetic clock in tests/demos.
struct FpsClassification {
    ClassifiedValue target_guest_fps;    // 60: TARGET, not a result.
    ClassifiedValue historical_pilot;    // 46.244: HISTORICAL, not reproduced.
    std::optional<ClassifiedValue> measured;  // Absent unless actually run.
};
FpsClassification classify_fps(
    std::optional<double> synthetic_measured_fps = std::nullopt);

// Deadline-based pacing limiter driven by an injected monotonic clock
// (nanoseconds). acquire() reserves the next present slot and returns how
// long the caller should wait; it never sleeps, so tests use synthetic time.
// Late frames do not cause a catch-up spiral: beyond max_late_intervals the
// schedule resyncs to now and the miss is counted.
class FramePacer {
public:
    explicit FramePacer(double target_fps = 60.0,
                        std::uint32_t max_late_intervals = 3);

    double target_fps() const { return target_fps_; }
    std::uint64_t interval_ns() const { return interval_ns_; }

    struct Decision {
        std::uint64_t wait_ns = 0;      // Sleep this long before presenting.
        std::uint64_t slot_ns = 0;      // Reserved present time (clock ns).
        std::uint64_t frame_index = 0;
        std::int64_t lateness_ns = 0;   // >0 if the slot was already past.
        bool resynced = false;          // Schedule was reset to now.
        bool missed_deadline = false;   // Lateness exceeded half an interval.
    };
    Decision acquire(std::uint64_t now_ns);
    void reset();

    // Feed actual present timestamps to measure achieved pacing (synthetic
    // in tests). Returns false for non-monotonic timestamps.
    bool record_present(std::uint64_t now_ns);
    std::optional<double> measured_fps_ema() const;
    std::uint64_t max_jitter_ns() const { return max_jitter_ns_; }

    std::uint64_t frames_reserved() const { return frame_index_; }
    std::uint64_t missed_deadlines() const { return missed_; }
    std::uint64_t resyncs() const { return resyncs_; }
    std::uint64_t total_wait_ns() const { return total_wait_ns_; }

private:
    double target_fps_;
    std::uint64_t interval_ns_;
    std::uint32_t max_late_intervals_;
    bool started_ = false;
    std::uint64_t next_slot_ns_ = 0;
    std::uint64_t frame_index_ = 0;
    std::uint64_t missed_ = 0;
    std::uint64_t resyncs_ = 0;
    std::uint64_t total_wait_ns_ = 0;
    std::optional<std::uint64_t> last_present_ns_;
    std::optional<double> ema_interval_ns_;
    std::uint64_t max_jitter_ns_ = 0;
};

}  // namespace div5::pacing
