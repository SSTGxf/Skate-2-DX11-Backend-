/**
 * @file        graphics/gpu_telemetry.h
 * @brief       Per-frame GPU emulation statistics for benchmarks and diagnostics.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace rex::graphics {

// Accumulated within a frame.
#define REX_GPU_TELEMETRY_COUNTERS(X)                                             \
  X(kDraws, "draws")                                                              \
  X(kDispatches, "dispatches")                                                    \
  X(kHostVertices, "host_vertices")                                               \
  X(kPipelineChanges, "pipeline_changes")                                         \
  X(kPipelinesCreated, "pipelines_created")                                       \
  X(kStateObjectsCreated, "state_objects_created")                                \
  X(kStateCreationMicroseconds, "state_creation_us")                              \
  X(kShadersTranslated, "shaders_translated")                                     \
  X(kShaderTranslationMicroseconds, "shader_translation_us")                      \
  X(kShaderCacheHits, "shader_cache_hits")                                        \
  X(kShaderCacheMisses, "shader_cache_misses")                                    \
  X(kHostShaderCreationMicroseconds, "host_shader_creation_us")                   \
  X(kRenderTargetTransferDraws, "rt_transfer_draws")                              \
  X(kRenderTargetTransferTiles, "rt_transfer_tiles")                              \
  X(kResolveCopies, "resolve_copies")                                             \
  X(kResolveClears, "resolve_clears")                                             \
  /* CPU to GPU, estimated from what's requested from the API - not measured */   \
  /* bus traffic. */                                                              \
  X(kUploadBytes, "upload_bytes")                                                 \
  X(kConstantBytes, "constant_bytes")                                             \
  X(kIndexBytes, "index_bytes")                                                   \
  /* GPU to CPU, also requested, not measured. */                                 \
  X(kReadbackBytes, "readback_bytes")                                             \
  X(kGpuCopyBytes, "gpu_copy_bytes")                                              \
  X(kMemExportVertexDraws, "memexport_vertex_draws")                              \
  X(kMemExportPixelDraws, "memexport_pixel_draws")                                \
  X(kMemExportBytes, "memexport_bytes")                                           \
  X(kMemExportUnresolved, "memexport_unresolved_draws")                           \
  X(kReadbackWaits, "readback_waits")                                             \
  X(kReadbackWaitMicroseconds, "readback_wait_us")                                \
  X(kOcclusionWaits, "occlusion_waits")                                           \
  X(kOcclusionWaitMicroseconds, "occlusion_wait_us")                              \
  X(kFrameQueueWaits, "frame_queue_waits")                                        \
  X(kFrameQueueWaitMicroseconds, "frame_queue_wait_us")                           \
  X(kFailedDraws, "failed_draws")

// The last known value.
#define REX_GPU_TELEMETRY_GAUGES(X)                                 \
  X(kTextureBytes, "texture_bytes")                                 \
  X(kTextureCount, "texture_count")                                 \
  X(kRenderTargetBytes, "render_target_bytes")                      \
  X(kScaledResolveBytes, "scaled_resolve_bytes")                    \
  X(kBufferBytes, "buffer_bytes")                                   \
  X(kMemoryBudgetBytes, "memory_budget_bytes")                      \
  X(kAdapterMemoryUsedBytes, "adapter_memory_used_bytes")           \
  X(kAdapterMemoryBudgetBytes, "adapter_memory_budget_bytes")       \
  X(kPresentsSubmitted, "presents_submitted")                       \
  X(kPresentsDisplayed, "presents_displayed")                       \
  X(kPresentsRepeated, "presents_of_repeated_guest_frames")         \
  X(kGuestFramesReplaced, "guest_frames_never_presented")           \
  X(kPresentLockedMicroseconds, "present_locked_us")

// Frame times are measured between guest swaps on the GPU commands thread, so
// this is the rate of new guest frames, not of presents.
//
// Not thread-safe, for use on the GPU commands thread only.
class GpuTelemetry {
 public:
  enum Counter : uint32_t {
#define REX_X(id, name) id,
    REX_GPU_TELEMETRY_COUNTERS(REX_X)
#undef REX_X
        kCounterCount,
  };
  enum Gauge : uint32_t {
#define REX_X(id, name) id,
    REX_GPU_TELEMETRY_GAUGES(REX_X)
#undef REX_X
        kGaugeCount,
  };

  struct FrameTimeStatistics {
    size_t frame_count = 0;
    double duration_seconds = 0.0;
    double average_fps = 0.0;
    double average_ms = 0.0;
    double p50_ms = 0.0;
    double p95_ms = 0.0;
    double p99_ms = 0.0;
    double p99_9_ms = 0.0;
    double max_ms = 0.0;
    // Frame rate for the average time of the slowest 1% and 0.1% of the frames.
    double low_1_percent_fps = 0.0;
    double low_0_1_percent_fps = 0.0;
  };
  static FrameTimeStatistics CalculateFrameTimeStatistics(std::vector<float> frame_times_ms);

  // Accumulates the time from the construction to the destruction, and
  // optionally counts the event.
  class ScopedTimer {
   public:
    ScopedTimer(GpuTelemetry& telemetry, Counter microseconds)
        : telemetry_(telemetry),
          microseconds_(microseconds),
          start_(std::chrono::steady_clock::now()) {}
    ScopedTimer(const ScopedTimer&) = delete;
    ScopedTimer& operator=(const ScopedTimer&) = delete;
    ~ScopedTimer() {
      telemetry_.Add(microseconds_, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                                 std::chrono::steady_clock::now() - start_)
                                                 .count()));
    }

   private:
    GpuTelemetry& telemetry_;
    Counter microseconds_;
    std::chrono::steady_clock::time_point start_;
  };

  ~GpuTelemetry() { Shutdown(); }

  // Opens the output files according to the configuration variables. The
  // properties are written as strings.
  void Initialize(std::vector<std::pair<std::string, std::string>> properties);
  void Shutdown();

  void Add(Counter counter, uint64_t count = 1) { frame_counters_[counter] += count; }
  void Set(Gauge gauge, uint64_t value) { gauges_[gauge] = value; }
  uint64_t GetFrame(Counter counter) const { return frame_counters_[counter]; }
  uint64_t GetTotal(Counter counter) const { return totals_[counter] + frame_counters_[counter]; }
  uint64_t Get(Gauge gauge) const { return gauges_[gauge]; }
  uint64_t frame() const { return frame_; }

  // Whether something is logged, for skipping expensive queries otherwise.
  bool IsRecording() const { return recording_; }

  // The GPU time becomes known a few frames later. It's written to the row of the
  // frame it's for.
  void SetGpuTime(uint64_t frame, double milliseconds);
  // Called on every guest swap.
  void EndFrame();

  std::string BuildJsonSummary() const;

 private:
  // Rows are held until the GPU time is known, or for this number of frames.
  static constexpr size_t kPendingRowCount = 8;
  struct Row {
    uint64_t frame = 0;
    double time_seconds = 0.0;
    double frame_ms = 0.0;
    double gpu_ms = -1.0;
    std::array<uint64_t, kCounterCount> counters{};
    std::array<uint64_t, kGaugeCount> gauges{};
  };

  void WriteRow(const Row& row);
  void WriteJson() const;

  bool recording_ = false;
  std::FILE* csv_file_ = nullptr;
  std::string json_path_;
  double skip_seconds_ = 0.0;
  std::vector<std::pair<std::string, std::string>> properties_;

  std::chrono::steady_clock::time_point start_time_;
  std::chrono::steady_clock::time_point last_frame_time_;
  std::chrono::steady_clock::time_point last_json_time_;
  bool has_last_frame_ = false;
  uint64_t frame_ = 0;

  std::array<uint64_t, kCounterCount> frame_counters_{};
  std::array<uint64_t, kCounterCount> totals_{};
  std::array<uint64_t, kGaugeCount> gauges_{};
  std::array<uint64_t, kGaugeCount> gauge_maximums_{};
  std::vector<Row> pending_rows_;
  std::vector<float> frame_times_ms_;
  std::vector<float> gpu_times_ms_;
};

}  // namespace rex::graphics
