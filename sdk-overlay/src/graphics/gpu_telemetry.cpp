/**
 * @file        graphics/gpu_telemetry.cpp
 * @brief       Per-frame GPU emulation statistics for benchmarks and diagnostics.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/graphics/gpu_telemetry.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numeric>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

REXCVAR_DEFINE_STRING(gpu_telemetry_csv, "", "GPU/Telemetry",
                      "Path to write the GPU emulation statistics of every guest frame to "
                      "(empty = disabled)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(gpu_telemetry_json, "", "GPU/Telemetry",
                      "Path to write the summary of the session to, updated every 10 seconds and "
                      "when closing (empty = disabled)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(gpu_telemetry_skip_seconds, 0.0, "GPU/Telemetry",
                      "Time after the first frame not to include in the frame time statistics of "
                      "the summary, such as for loading to the scene being measured")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::graphics {

namespace {

constexpr const char* kCounterNames[] = {
#define REX_X(id, name) name,
    REX_GPU_TELEMETRY_COUNTERS(REX_X)
#undef REX_X
};
constexpr const char* kGaugeNames[] = {
#define REX_X(id, name) name,
    REX_GPU_TELEMETRY_GAUGES(REX_X)
#undef REX_X
};

std::string EscapeJson(const std::string& text) {
  std::string escaped;
  for (char c : text) {
    if (c == '"' || c == '\\') {
      escaped += '\\';
      escaped += c;
    } else if (uint8_t(c) < 0x20) {
      escaped += fmt::format("\\u{:04x}", uint32_t(uint8_t(c)));
    } else {
      escaped += c;
    }
  }
  return escaped;
}

// In the order of GpuPhase.
constexpr const char* kGpuPhaseNames[] = {
    "transfer",         "resolve", "output", "texture_load", "color_transfer", "depth_transfer",
    "stencil_transfer", "fill",    "dump"};
static_assert(std::size(kGpuPhaseNames) == GpuTelemetry::kGpuPhaseCount);

std::string FormatStatistics(const GpuTelemetry::FrameTimeStatistics& statistics,
                             const char* indent) {
  return fmt::format(
      "{{\n"
      "{0}  \"frames\": {1},\n"
      "{0}  \"duration_seconds\": {2:.3f},\n"
      "{0}  \"average_fps\": {3:.3f},\n"
      "{0}  \"low_1_percent_fps\": {4:.3f},\n"
      "{0}  \"low_0_1_percent_fps\": {5:.3f},\n"
      "{0}  \"average_ms\": {6:.3f},\n"
      "{0}  \"p50_ms\": {7:.3f},\n"
      "{0}  \"p95_ms\": {8:.3f},\n"
      "{0}  \"p99_ms\": {9:.3f},\n"
      "{0}  \"p99_9_ms\": {10:.3f},\n"
      "{0}  \"max_ms\": {11:.3f}\n"
      "{0}}}",
      indent, statistics.frame_count, statistics.duration_seconds, statistics.average_fps,
      statistics.low_1_percent_fps, statistics.low_0_1_percent_fps, statistics.average_ms,
      statistics.p50_ms, statistics.p95_ms, statistics.p99_ms, statistics.p99_9_ms,
      statistics.max_ms);
}

}  // namespace

GpuTelemetry::FrameTimeStatistics GpuTelemetry::CalculateFrameTimeStatistics(
    std::vector<float> frame_times_ms) {
  FrameTimeStatistics statistics;
  if (frame_times_ms.empty()) {
    return statistics;
  }
  std::sort(frame_times_ms.begin(), frame_times_ms.end());
  size_t count = frame_times_ms.size();
  double total = std::accumulate(frame_times_ms.begin(), frame_times_ms.end(), 0.0);
  statistics.frame_count = count;
  statistics.duration_seconds = total * 0.001;
  statistics.average_ms = total / double(count);
  auto to_fps = [](double ms) { return ms > 0.0 ? 1000.0 / ms : 0.0; };
  statistics.average_fps = to_fps(statistics.average_ms);
  // Nearest rank.
  auto percentile = [&](double fraction) {
    size_t rank = size_t(std::ceil(fraction * double(count)));
    return double(frame_times_ms[std::clamp(rank, size_t(1), count) - 1]);
  };
  statistics.p50_ms = percentile(0.5);
  statistics.p95_ms = percentile(0.95);
  statistics.p99_ms = percentile(0.99);
  statistics.p99_9_ms = percentile(0.999);
  statistics.max_ms = double(frame_times_ms.back());
  auto slowest_average_fps = [&](double fraction) {
    size_t slowest_count = std::max(size_t(std::ceil(fraction * double(count))), size_t(1));
    return to_fps(std::accumulate(frame_times_ms.end() - ptrdiff_t(slowest_count),
                                  frame_times_ms.end(), 0.0) /
                  double(slowest_count));
  };
  statistics.low_1_percent_fps = slowest_average_fps(0.01);
  statistics.low_0_1_percent_fps = slowest_average_fps(0.001);
  return statistics;
}

void GpuTelemetry::Initialize(std::vector<std::pair<std::string, std::string>> properties) {
  Shutdown();
  properties_ = std::move(properties);
  json_path_ = REXCVAR_GET(gpu_telemetry_json);
  skip_seconds_ = REXCVAR_GET(gpu_telemetry_skip_seconds);
  std::string csv_path = REXCVAR_GET(gpu_telemetry_csv);
  if (!csv_path.empty()) {
    csv_file_ = rex::filesystem::OpenFile(rex::to_path(csv_path), "w");
    if (!csv_file_) {
      REXGPU_ERROR("Failed to open {} for writing GPU telemetry", csv_path);
    } else {
      std::string header = "frame,time_s,frame_ms,gpu_ms";
      for (const char* name : kGpuPhaseNames) {
        header += fmt::format(",gpu_{}_ms", name);
      }
      for (const char* name : kCounterNames) {
        header += ',';
        header += name;
      }
      for (const char* name : kGaugeNames) {
        header += ',';
        header += name;
      }
      header += '\n';
      std::fwrite(header.data(), 1, header.size(), csv_file_);
    }
  }
  recording_ = csv_file_ || !json_path_.empty();
  frame_ = 0;
  has_last_frame_ = false;
  presentation_sample_seconds_ = 0;
  presentation_first_ = {};
  presentation_intervals_ = 0;
  frame_counters_ = {};
  totals_ = {};
  gauges_ = {};
  gauge_maximums_ = {};
  pending_rows_.clear();
  frame_times_ms_.clear();
  gpu_times_ms_.clear();
  gpu_phase_totals_ms_ = {};
  gpu_phase_frame_count_ = 0;
}

void GpuTelemetry::Shutdown() {
  if (!recording_) {
    return;
  }
  for (const Row& row : pending_rows_) {
    WriteRow(row);
  }
  pending_rows_.clear();
  if (csv_file_) {
    std::fclose(csv_file_);
    csv_file_ = nullptr;
  }
  WriteJson();
  recording_ = false;
}

void GpuTelemetry::SetGpuTime(uint64_t frame, double milliseconds, const GpuPhaseTimes* phases) {
  for (Row& row : pending_rows_) {
    if (row.frame == frame) {
      row.gpu_ms = milliseconds;
      if (phases) {
        row.has_gpu_phases = true;
        row.gpu_phases = *phases;
      }
      if (row.time_seconds >= skip_seconds_) {
        gpu_times_ms_.push_back(float(milliseconds));
        if (phases) {
          for (uint32_t i = 0; i < kGpuPhaseCount; ++i) {
            gpu_phase_totals_ms_[i] += (*phases)[i];
          }
          ++gpu_phase_frame_count_;
        }
      }
      break;
    }
  }
}

void GpuTelemetry::AddToFrame(uint64_t frame, Counter counter, uint64_t count) {
  if (frame == frame_) {
    Add(counter, count);
    return;
  }
  totals_[counter] += count;
  for (Row& row : pending_rows_) {
    if (row.frame == frame) {
      row.counters[counter] += count;
      break;
    }
  }
}

void GpuTelemetry::EndFrame() {
  auto now = std::chrono::steady_clock::now();
  if (!has_last_frame_) {
    has_last_frame_ = true;
    start_time_ = now;
    last_json_time_ = now;
    last_frame_time_ = now;
  }
  for (uint32_t i = 0; i < kCounterCount; ++i) {
    totals_[i] += frame_counters_[i];
  }
  for (uint32_t i = 0; i < kGaugeCount; ++i) {
    gauge_maximums_[i] = std::max(gauge_maximums_[i], gauges_[i]);
  }
  if (recording_) {
    Row row;
    row.frame = frame_;
    row.time_seconds = std::chrono::duration<double>(now - start_time_).count();
    row.frame_ms = std::chrono::duration<double, std::milli>(now - last_frame_time_).count();
    row.counters = frame_counters_;
    row.gauges = gauges_;
    if (!frame_) presentation_first_ = gauges_;
    else {
      presentation_sample_seconds_ = row.time_seconds;
      presentation_intervals_ = frame_;
    }
    // The first frame has no beginning.
    if (frame_ && row.time_seconds >= skip_seconds_) {
      frame_times_ms_.push_back(float(row.frame_ms));
    }
    LogSpike(row.frame_ms);
    if (pending_rows_.size() >= kPendingRowCount) {
      WriteRow(pending_rows_.front());
      pending_rows_.erase(pending_rows_.begin());
    }
    pending_rows_.push_back(row);
    if (now - last_json_time_ >= std::chrono::seconds(10)) {
      last_json_time_ = now;
      WriteJson();
      if (csv_file_) {
        std::fflush(csv_file_);
      }
    }
  }
  frame_counters_ = {};
  last_frame_time_ = now;
  ++frame_;
}

void GpuTelemetry::LogSpike(double frame_ms) {
  constexpr double kMinimumMilliseconds = 40.0;
  constexpr uint32_t kMaxCount = 100;
  const double usual_ms = usual_frame_ms_;
  // Not influenced much by the long frames themselves.
  usual_frame_ms_ += (std::min(frame_ms, usual_ms * 2.0 + 1.0) - usual_ms) * 0.05;
  if (frame_ < 2 || frame_ms < kMinimumMilliseconds || frame_ms < usual_ms * 2.0 ||
      logged_spike_count_ >= kMaxCount) {
    return;
  }
  ++logged_spike_count_;
  auto milliseconds = [this](Counter counter) { return double(frame_counters_[counter]) * 1e-6; };
  REXGPU_INFO(
      "Long frame {} at {:.1f} s: {:.1f} ms, usually {:.1f}. CPU: draws {:.1f} (uploads {:.1f}, "
      "first draws of pipelines {:.1f}, creating textures {:.1f}, loading them {:.1f}, creating "
      "render targets {:.1f}, transfers {:.1f}), resolves {:.1f}, swap {:.1f}, waiting for the game "
      "{:.1f}, for the queue {:.1f}. {} uploads of {:.1f} MB, {} pipelines, {} textures, {} "
      "textures loaded, {} shaders",
      frame_, std::chrono::duration<double>(last_frame_time_ - start_time_).count(), frame_ms,
      usual_ms, milliseconds(kDrawNanoseconds), milliseconds(kUploadNanoseconds),
      milliseconds(kFirstDrawNanoseconds), milliseconds(kTextureCreationNanoseconds),
      milliseconds(kTextureLoadNanoseconds), milliseconds(kRenderTargetCreationNanoseconds),
      milliseconds(kTransferNanoseconds), milliseconds(kResolveNanoseconds),
      milliseconds(kSwapNanoseconds), milliseconds(kGuestWaitNanoseconds),
      double(frame_counters_[kFrameQueueWaitMicroseconds]) * 1e-3, frame_counters_[kUploads],
      double(frame_counters_[kUploadBytes]) * 1e-6, frame_counters_[kPipelinesCreated],
      frame_counters_[kTexturesCreated], frame_counters_[kTextureLoads],
      frame_counters_[kShadersTranslated]);
}

void GpuTelemetry::WriteRow(const Row& row) {
  if (!csv_file_) {
    return;
  }
  std::string line = fmt::format("{},{:.4f},{:.4f},", row.frame, row.time_seconds, row.frame_ms);
  if (row.gpu_ms >= 0.0) {
    line += fmt::format("{:.4f}", row.gpu_ms);
  }
  for (double phase_ms : row.gpu_phases) {
    line += ',';
    if (row.has_gpu_phases) {
      line += fmt::format("{:.4f}", phase_ms);
    }
  }
  for (uint64_t value : row.counters) {
    line += fmt::format(",{}", value);
  }
  for (uint64_t value : row.gauges) {
    line += fmt::format(",{}", value);
  }
  line += '\n';
  std::fwrite(line.data(), 1, line.size(), csv_file_);
}

std::string GpuTelemetry::BuildJsonSummary() const {
  std::string json = "{\n  \"properties\": {";
  for (size_t i = 0; i < properties_.size(); ++i) {
    json += fmt::format("{}\n    \"{}\": \"{}\"", i ? "," : "", EscapeJson(properties_[i].first),
                        EscapeJson(properties_[i].second));
  }
  json += fmt::format("\n  }},\n  \"skipped_seconds\": {:.3f},\n", skip_seconds_);
  json += "  \"guest_frame_time\": " +
          FormatStatistics(CalculateFrameTimeStatistics(frame_times_ms_), "  ") + ",\n";
  if (presentation_sample_seconds_ > 0 && gauges_[kPresentsSubmitted]) {
    const auto delta = [this](Gauge g) {
      return gauges_[g] >= presentation_first_[g] ? gauges_[g] - presentation_first_[g] : 0;
    };
    const uint64_t submitted = delta(kPresentsSubmitted);
    const uint64_t repeated = std::min(submitted, delta(kPresentsRepeated));
    json += fmt::format(
        "  \"session_rates\": {{\"seconds\": {:.3f}, \"guest_swap_fps\": {:.3f}, "
        "\"present_submit_fps\": {:.3f}, \"unique_present_submit_fps\": {:.3f}, "
        "\"repeat_submit_fps\": {:.3f}}},\n",
        presentation_sample_seconds_, presentation_intervals_ / presentation_sample_seconds_,
        submitted / presentation_sample_seconds_, (submitted - repeated) / presentation_sample_seconds_,
        repeated / presentation_sample_seconds_);
  }
  // Statistics of the GPU busy time. The frame rates in it are what would be
  // possible if nothing else was limiting.
  json += "  \"gpu_time\": " +
          FormatStatistics(CalculateFrameTimeStatistics(gpu_times_ms_), "  ") + ",\n";
  if (gpu_phase_frame_count_) {
    json += "  \"gpu_time_parts\": {";
    for (uint32_t i = 0; i < kGpuPhaseCount; ++i) {
      json += fmt::format("{}\n    \"{}_average_ms\": {:.3f}", i ? "," : "", kGpuPhaseNames[i],
                          gpu_phase_totals_ms_[i] / double(gpu_phase_frame_count_));
    }
    json += "\n  },\n";
  }
  json += fmt::format("  \"total_frames\": {},\n  \"totals\": {{", frame_);
  for (uint32_t i = 0; i < kCounterCount; ++i) {
    json += fmt::format("{}\n    \"{}\": {}", i ? "," : "", kCounterNames[i], totals_[i]);
  }
  json += "\n  },\n  \"last\": {";
  for (uint32_t i = 0; i < kGaugeCount; ++i) {
    json += fmt::format("{}\n    \"{}\": {}", i ? "," : "", kGaugeNames[i], gauges_[i]);
  }
  json += "\n  },\n  \"maximum\": {";
  for (uint32_t i = 0; i < kGaugeCount; ++i) {
    json += fmt::format("{}\n    \"{}\": {}", i ? "," : "", kGaugeNames[i], gauge_maximums_[i]);
  }
  json += "\n  }\n}\n";
  return json;
}

void GpuTelemetry::WriteJson() const {
  if (json_path_.empty()) {
    return;
  }
  std::FILE* file = rex::filesystem::OpenFile(rex::to_path(json_path_), "w");
  if (!file) {
    REXGPU_ERROR("Failed to open {} for writing the GPU telemetry summary", json_path_);
    return;
  }
  std::string json = BuildJsonSummary();
  std::fwrite(json.data(), 1, json.size(), file);
  std::fclose(file);
}

}  // namespace rex::graphics
