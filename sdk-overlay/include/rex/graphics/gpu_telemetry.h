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
  /* Without stencil reference output: a pass for each stencil bit. How many of */ \
  /* them had any sample with the bit is known only with detailed profiling. */    \
  X(kStencilPasses, "stencil_passes")                                             \
  X(kStencilPassesAvoided, "stencil_passes_avoided")                              \
  X(kStencilPassesUsed, "stencil_passes_used")                                    \
  /* The tracking of the EDRAM contents, in tiles of depth, stencil or color. What */ \
  /* was requested gets copied, filled with a known value, or avoided because it */ \
  /* was already there, was cleared, was overwritten, or was never needed. */       \
  X(kEdramTilesRequested, "edram_tiles_requested")                                \
  X(kEdramTilesDeferred, "edram_tiles_deferred")                                  \
  X(kEdramTilesCopied, "edram_tiles_copied")                                      \
  X(kEdramStencilTilesCopied, "edram_stencil_tiles_copied")                       \
  X(kEdramTilesFilled, "edram_tiles_filled")                                      \
  X(kEdramTilesReturned, "edram_tiles_returned")                                  \
  X(kEdramTilesCleared, "edram_tiles_cleared")                                    \
  X(kEdramTilesOverwritten, "edram_tiles_overwritten")                            \
  X(kEdramTilesDead, "edram_tiles_dead")                                          \
  X(kEdramMaterializations, "edram_transfer_batches")                             \
  X(kDepthTransferDraws, "rt_depth_transfer_draws")                               \
  X(kFillDraws, "rt_fill_draws")                                                  \
  X(kFillWholeClears, "rt_fill_whole_clears")                                     \
  X(kRenderTargetsCreated, "render_targets_created")                              \
  X(kRenderTargetsDestroyed, "render_targets_destroyed")                          \
  X(kResolveDumps, "resolve_dump_dispatches")                                     \
  X(kResolveDumpsSkipped, "resolve_dumps_skipped")                                \
  X(kResolvesDirect, "resolves_direct")                                           \
  X(kResolvesRepeated, "resolves_repeated")                                       \
  X(kResolvesUnread, "resolves_overwritten_unread")                               \
  X(kResolveCopies, "resolve_copies")                                             \
  X(kResolveClears, "resolve_clears")                                             \
  /* CPU to GPU, estimated from what's requested from the API - not measured */   \
  /* bus traffic. */                                                              \
  X(kUploadBytes, "upload_bytes")                                                 \
  X(kUploads, "uploads")                                                          \
  X(kConstantBytes, "constant_bytes")                                             \
  X(kConstantUploads, "constant_uploads")                                         \
  X(kConstantUploadsSkipped, "constant_uploads_skipped")                          \
  X(kResourceBindingChanges, "resource_binding_changes")                          \
  X(kIndexBytes, "index_bytes")                                                   \
  X(kTexturesCreated, "textures_created")                                         \
  X(kTextureLoads, "texture_loads")                                               \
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
  /* Where the time of the GPU commands thread goes. The waiting for the guest */  \
  /* is for its commands, or for what it or the display does, in WAIT_REG_MEM. */ \
  /* The draws include the transfers, but not the resolves. */                    \
  X(kGuestWaitNanoseconds, "guest_wait_ns")                                       \
  X(kDrawNanoseconds, "draw_cpu_ns")                                              \
  X(kTransferNanoseconds, "rt_transfer_cpu_ns")                                   \
  X(kResolveNanoseconds, "resolve_cpu_ns")                                        \
  X(kSwapNanoseconds, "swap_cpu_ns")                                              \
  X(kUploadNanoseconds, "upload_cpu_ns")                                          \
  X(kTextureCreationNanoseconds, "texture_creation_cpu_ns")                       \
  X(kTextureLoadNanoseconds, "texture_load_cpu_ns")                               \
  X(kRenderTargetCreationNanoseconds, "render_target_creation_cpu_ns")            \
  X(kFirstDrawNanoseconds, "first_draw_of_pipeline_cpu_ns")                       \
  X(kFailedDraws, "failed_draws")                                                  \
  X(kTransferConstantUploadsSkipped, "rt_constant_uploads_skipped")               \
  X(kTransferResourceBindsSkipped, "rt_resource_binds_skipped")                   \
  X(kTransferShaderBindsSkipped, "rt_shader_binds_skipped")                        \
  X(kFenceExplicitFlushes, "fence_explicit_flushes") \
  X(kResidentTilesRequested, "resident_edram_tiles_requested") \
  X(kResidentTilesReused, "resident_edram_tiles_reused") \
  X(kUploadReadAheadBytes, "upload_readahead_bytes") \
  X(kStagedUploadBytes, "staged_upload_bytes") \
  X(kStagingFallbacks, "staging_busy_fallbacks") \
  X(kTextureEvictions, "texture_evictions") \
  X(kTextureEvictedBytes, "texture_evicted_bytes")

// The last known value.
#define REX_GPU_TELEMETRY_GAUGES(X)                                 \
  X(kEdramTilesPending, "edram_tiles_pending")                      \
  X(kEdramTilesPendingPeak, "edram_tiles_pending_peak")             \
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
  X(kPresentLockedMicroseconds, "present_locked_us")                \
  X(kInputWidth, "presentation_input_width")                        \
  X(kInputHeight, "presentation_input_height")                      \
  X(kOutputWidth, "presentation_output_width")                      \
  X(kOutputHeight, "presentation_output_height")                    \
  X(kFsrFrames, "fsr_measured_frames")                              \
  X(kFsrEasuMicroseconds, "fsr_easu_us")                            \
  X(kFsrRcasMicroseconds, "fsr_rcas_us")                            \
  X(kFsrBytes, "fsr_bytes") \
  X(kStagingBytes, "resident_staging_bytes") \
  X(kReadbackAllocationBytes, "readback_allocation_bytes") \
  X(kTextureBudgetBytes, "texture_budget_bytes") \
  X(kResidencyPressure, "residency_pressure")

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

  // Parts of the GPU time of a frame. The rest is mostly the draws of the guest.
  enum GpuPhase : uint32_t {
    // Between render targets sharing the same EDRAM.
    kGpuTransfers,
    // From the EDRAM to the memory, with the transfers and the clears they need.
    kGpuResolves,
    // Preparing the guest output for the presenter.
    kGpuOutput,
    // From the memory to textures.
    kGpuTextureLoads,
    // Within the above, measured only if detailed profiling is enabled.
    kGpuPhaseFirstDetail,
    kGpuColorTransfers = kGpuPhaseFirstDetail,
    kGpuDepthTransfers,
    kGpuStencilTransfers,
    kGpuFills,
    kGpuDumps,
    kGpuPhaseCount,
  };
  using GpuPhaseTimes = std::array<double, kGpuPhaseCount>;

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

  // For what's done thousands of times in a frame: doesn't lose the fractions of a
  // microsecond, and does nothing if not recording.
  class ScopedNanosecondTimer {
   public:
    ScopedNanosecondTimer(GpuTelemetry& telemetry, Counter nanoseconds)
        : telemetry_(telemetry.IsRecording() ? &telemetry : nullptr), nanoseconds_(nanoseconds) {
      if (telemetry_) {
        start_ = std::chrono::steady_clock::now();
      }
    }
    ScopedNanosecondTimer(const ScopedNanosecondTimer&) = delete;
    ScopedNanosecondTimer& operator=(const ScopedNanosecondTimer&) = delete;
    ~ScopedNanosecondTimer() {
      if (telemetry_) {
        telemetry_->Add(nanoseconds_,
                        uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - start_)
                                     .count()));
      }
    }

   private:
    GpuTelemetry* telemetry_;
    Counter nanoseconds_;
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
  void SetGpuTime(uint64_t frame, double milliseconds, const GpuPhaseTimes* phases = nullptr);
  // For counters known later as well.
  void AddToFrame(uint64_t frame, Counter counter, uint64_t count);
  // Called on every guest swap.
  void EndFrame();

  std::string BuildJsonSummary() const;

 private:
  // Logs what took the time in a frame much longer than the usual ones.
  void LogSpike(double frame_ms);

  // Rows are held until the GPU time is known, or for this number of frames.
  static constexpr size_t kPendingRowCount = 8;
  struct Row {
    uint64_t frame = 0;
    double time_seconds = 0.0;
    double frame_ms = 0.0;
    double gpu_ms = -1.0;
    bool has_gpu_phases = false;
    GpuPhaseTimes gpu_phases{};
    std::array<uint64_t, kCounterCount> counters{};
    std::array<uint64_t, kGaugeCount> gauges{};
  };

  void WriteRow(const Row& row);
  void WriteJson() const;

  bool recording_ = false;
  double usual_frame_ms_ = 0.0;
  uint32_t logged_spike_count_ = 0;
  std::FILE* csv_file_ = nullptr;
  std::string json_path_;
  double skip_seconds_ = 0.0;
  std::vector<std::pair<std::string, std::string>> properties_;

  std::chrono::steady_clock::time_point start_time_;
  std::chrono::steady_clock::time_point last_frame_time_;
  std::chrono::steady_clock::time_point last_json_time_;
  bool has_last_frame_ = false;
  double presentation_sample_seconds_ = 0;
  std::array<uint64_t, kGaugeCount> presentation_first_{};
  uint64_t presentation_intervals_ = 0;
  uint64_t frame_ = 0;

  std::array<uint64_t, kCounterCount> frame_counters_{};
  std::array<uint64_t, kCounterCount> totals_{};
  std::array<uint64_t, kGaugeCount> gauges_{};
  std::array<uint64_t, kGaugeCount> gauge_maximums_{};
  std::vector<Row> pending_rows_;
  std::vector<float> frame_times_ms_;
  std::vector<float> gpu_times_ms_;
  GpuPhaseTimes gpu_phase_totals_ms_{};
  size_t gpu_phase_frame_count_ = 0;
};

}  // namespace rex::graphics
