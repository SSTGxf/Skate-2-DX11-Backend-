/**
 * @file        graphics/d3d11/command_processor.h
 * @brief       Direct3D 11 (feature level 11_0) command processor.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Derived from the Direct3D 11 backend of ShiftGlue, which is based on the
 *              Direct3D 12 backend of Xenia, Copyright 2022 Ben Vanik (BSD license).
 */

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/graphics/command_processor.h>
#include <rex/graphics/d3d11/graphics_system.h>
#include <rex/graphics/d3d11/pipeline_cache.h>
#include <rex/graphics/d3d11/primitive_processor.h>
#include <rex/graphics/d3d11/render_target_cache.h>
#include <rex/graphics/d3d11/shared_memory.h>
#include <rex/graphics/d3d11/texture_cache.h>
#include <rex/graphics/gpu_telemetry.h>
#include <rex/graphics/pipeline/shader/dxbc_translator.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/d3d11/d3d11_provider.h>

namespace rex::graphics::d3d11 {

// Feature level 11_0 command processor.
//
// Threading: everything here, in the shared memory, texture cache, pipeline
// cache, primitive processor and the render target cache runs on the GPU
// commands thread, which owns the device's immediate context. The presenter
// (UI thread) never binds state on the immediate context: it records into a
// deferred context and executes it with RestoreContextState.
//
// State ownership: guest draws bind their full pipeline state through a
// shadow of what was last bound, so redundant binds are skipped. Any other
// code that changes immediate context state (compute dispatches for texture
// loads and resolves, render target transfer and clear draws) must call
// InvalidateGuestDrawState() afterwards; the next guest draw then rebinds
// everything. Code that binds a UAV of a resource must unbind it after use
// (D3D11 unbinds a resource's SRVs while it is bound for writing and the
// debug layer reports it), for instance with UnbindComputeResources().
//
// There are no submissions in D3D11. Frames are fenced with event queries:
// GetCurrentFrame() is the guest frame being recorded, GetCompletedFrame() the
// newest one the GPU has finished. Resource lifetime needs no deferral (the
// runtime keeps resources alive while the GPU uses them).
class D3D11CommandProcessor : public CommandProcessor {
 public:
  explicit D3D11CommandProcessor(D3D11GraphicsSystem* graphics_system,
                                 system::KernelState* kernel_state);
  ~D3D11CommandProcessor();

  void ClearCaches() override;
  void InvalidateGpuMemory() override;

  void InitializeShaderStorage(const std::filesystem::path& cache_root, uint32_t title_id,
                               bool blocking) override;

  ui::d3d11::D3D11Provider& GetD3D11Provider() const {
    return *static_cast<ui::d3d11::D3D11Provider*>(graphics_system_->provider());
  }
  ID3D11Device* GetDevice() const { return GetD3D11Provider().GetDevice(); }
  ID3D11DeviceContext* GetContext() const { return GetD3D11Provider().GetImmediateContext(); }

  D3D11SharedMemory& GetSharedMemory() const { return *shared_memory_; }
  D3D11TextureCache& GetTextureCache() const { return *texture_cache_; }
  D3D11RenderTargetCache& GetRenderTargetCache() const { return *render_target_cache_; }

  GpuTelemetry& telemetry() { return telemetry_; }

  uint64_t GetCurrentFrame() const { return frame_current_; }
  uint64_t GetCompletedFrame() const { return frame_completed_; }

  // Call after binding anything on the immediate context outside the guest
  // draw path.
  void InvalidateGuestDrawState() { guest_draw_state_valid_ = false; }
  // Unbinds the compute shader's SRVs (slots [0, srv_count)), UAVs (slots
  // [0, uav_count)) and constant buffers (slots [0, cbuffer_count)).
  void UnbindComputeResources(uint32_t srv_count, uint32_t uav_count, uint32_t cbuffer_count = 0);
  // Must be done before binding the shared memory for writing.
  void UnbindSharedMemoryFromGraphics();
  // Measures the GPU time of what's submitted within the scope, if statistics are recorded.
  // Within another scope, belongs to the outer one, except for the details, which are also
  // measured on their own if enabled.
  class GpuPhaseScope {
   public:
    GpuPhaseScope(D3D11CommandProcessor& command_processor, GpuTelemetry::GpuPhase phase)
        : command_processor_(command_processor),
          index_(command_processor.BeginGpuPhase(phase)) {}
    GpuPhaseScope(const GpuPhaseScope&) = delete;
    GpuPhaseScope& operator=(const GpuPhaseScope&) = delete;
    ~GpuPhaseScope() {
      if (index_ != SIZE_MAX) {
        command_processor_.EndGpuPhase(index_);
      }
    }

   private:
    D3D11CommandProcessor& command_processor_;
    size_t index_;
  };

  // Returns a begun query to be ended after the draw, or null if statistics aren't recorded.
  ID3D11Query* BeginStencilPassQuery();

  void CountDispatch() { telemetry_.Add(GpuTelemetry::kDispatches); }

  // Waits until the GPU has executed everything issued so far (for one-off
  // readbacks). Returns false if the device was lost or shutdown was
  // requested.
  bool AwaitGpuIdle();
  bool IsShutdownRequested() const { return !worker_running_.load(); }

  void SetViewport(const D3D11_VIEWPORT& viewport);
  void SetScissorRect(const D3D11_RECT& scissor_rect);

  // Copies a guest physical range of the shared memory mirror (with the GPU's
  // writes) to `out`, waiting for the GPU.
  bool ReadbackSharedMemory(uint32_t address, uint32_t length, std::vector<uint8_t>& out);

  std::string GetWindowTitleText() const;

 protected:
  bool SetupContext() override;
  void ShutdownContext() override;

  void WriteRegister(uint32_t index, uint32_t value) override;
  void WriteRegistersFromMem(uint32_t start_index, uint32_t* base, uint32_t num_registers) override;
  bool ExecutePacketType3_EVENT_WRITE_ZPD(memory::RingBuffer* reader, uint32_t packet,
                                          uint32_t count) override;

  void OnGammaRamp256EntryTableValueWritten() override;
  void OnGammaRampPWLValueWritten() override;

  void IssueSwap(uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
                 uint32_t frontbuffer_height) override;

  void OnPrimaryBufferEnd() override;
  void OnCpuVisibleSynchronization() override;

  Shader* LoadShader(xenos::ShaderType shader_type, uint32_t guest_address,
                     const uint32_t* host_address, uint32_t dword_count) override;

  bool IssueDraw(xenos::PrimitiveType primitive_type, uint32_t index_count,
                 IndexBufferInfo* index_buffer_info, bool major_mode_explicit) override;
  bool IssueCopy() override;

  void PrepareForWait() override;
  void ReturnFromWait() override;

 private:
  static constexpr uint32_t kQueueFrames = 3;
  static constexpr uint32_t kMaxFramesInFlight = 2;
  static_assert(kMaxFramesInFlight <= kQueueFrames);

  // Constant buffer slots of guest shaders (the DXBC translator's CbufferRegister
  // order: b0 system, b1 float constants, b2 bool and loop, b3 fetch).
  enum : uint32_t {
    kCbufferSystem,
    kCbufferFloat,
    kCbufferBoolLoop,
    kCbufferFetch,
    kCbufferCount,
  };

  void BeginFrameIfNeeded();
  void EndFrame();
  void UpdateCompletedFrame();
  bool CheckDeviceLost();

  void UpdateFixedFunctionState(const draw_util::ViewportInfo& viewport_info,
                                const draw_util::Scissor& scissor, bool primitive_polygonal,
                                reg::RB_DEPTHCONTROL normalized_depth_control);
  bool IsVertexFetchConstantValid(uint32_t vfetch_index,
                                  const xenos::xe_gpu_vertex_fetch_t& vfetch_constant) const;
  // Awaits the last closed frame for WAIT_UNTIL 3D idle and clean.
  void MaybeSynchronizePresentIdleClean(uint32_t index, uint32_t value);
  // Waits for the end of the frame, returns false if the device was lost.
  bool AwaitFrame(uint64_t frame);

  void UpdateSystemConstantValues(bool pixel_memexport_enabled, bool primitive_polygonal,
                                  uint32_t line_loop_closing_index,
                                  xenos::Endian index_endian,
                                  const draw_util::ViewportInfo& viewport_info,
                                  uint32_t used_texture_mask,
                                  reg::RB_DEPTHCONTROL normalized_depth_control,
                                  uint32_t normalized_color_mask);
  bool UpdateConstantBuffers(const D3D11Shader* vertex_shader, const D3D11Shader* pixel_shader);
  // Appends the textures and the samplers of the shader in the translator's
  // binding order.
  bool GatherShaderResources(const D3D11Shader* shader);
  // With tessellation, the guest vertex shader is the domain shader.
  bool UpdateBindings(const D3D11Shader* vertex_shader, const D3D11Shader* pixel_shader,
                      bool has_geometry_shader,
                      bool tessellated);
  bool GetIndexBuffer(const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
                      ID3D11Buffer*& buffer_out, DXGI_FORMAT& format_out, uint32_t& offset_out);

  // Memory export. See the target_sm_5_0 comment in DxbcShaderTranslator for how
  // it's done on the feature level 11_0.
  bool RequestMemExportRanges(const Shader& shader, std::vector<draw_util::MemExportRange>& ranges);
  // Fills the buffer pixel shaders write to with what's in the shared memory.
  // Returns nullptr if the export can't be done.
  ID3D11UnorderedAccessView* PreparePixelMemExport();
  void FinishPixelMemExport();
  bool DispatchVertexMemExport(
      D3D11Shader& vertex_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result);
  // Marks the memory as written, and performs or schedules the readback.
  void CompleteMemExport(const std::vector<draw_util::MemExportRange>& ranges);

  // CPU readback.
  struct ReadbackBuffer {
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffers[2];
    uint32_t sizes[2] = {};
    uint32_t written_sizes[2] = {};
    uint32_t current_index = 0;
    uint64_t last_used_frame = 0;
  };
  using ReadbackBufferMap = std::unordered_map<uint64_t, ReadbackBuffer>;
  bool EnsureReadbackBuffer(Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer, uint32_t& buffer_size,
                            uint32_t size);
  // Maps for reading, waiting for the GPU if it hasn't written the data yet.
  const uint8_t* MapReadbackBuffer(ID3D11Buffer* buffer);
  void CopySharedMemoryToBuffer(ID3D11Buffer* destination, uint32_t destination_offset,
                                uint32_t address, uint32_t length);
  void ReadbackMemExportDelayed(const std::vector<draw_util::MemExportRange>& ranges);
  void ReadbackResolve(uint32_t address, uint32_t length, ReadbackResolveMode mode);
  // Copies the result of the last resolve, at the unscaled resolution.
  bool CopyResolveForReadback(ID3D11Buffer* readback_buffer, uint32_t address, uint32_t length);
  // Schedules the exact copying of the range to the guest memory before the guest
  // CPU can know that the GPU has completed the work.
  void ScheduleReadback(uint32_t address, uint32_t length);
  void FlushScheduledReadbacks();
  void EvictOldReadbackBuffers();

  void UpdateMemoryStatistics();

  bool InitializeOcclusionQueries();
  bool BeginGuestOcclusionQuery(uint32_t sample_count_address);
  bool EndGuestOcclusionQuery(uint32_t sample_count_address,
                              xenos::xe_gpu_depth_sample_counts* sample_counts);
  void WriteGuestOcclusionResult(xenos::xe_gpu_depth_sample_counts* sample_counts,
                                 uint64_t samples);

  bool InitializeGammaAndFxaa();
  void InvalidateAllConstantBuffers();

  bool device_lost_ = false;

  bool cache_clear_requested_ = false;
  bool present_idle_clean_sync_enabled_ = false;
  // For telemetry.
  std::optional<std::chrono::steady_clock::time_point> guest_wait_start_;

  GpuTelemetry telemetry_;
  D3D11RenderTargetCache::Statistics telemetry_render_target_statistics_;
  EdramTracker::Statistics telemetry_tracker_statistics_;

  bool frame_open_ = false;
  uint64_t frame_current_ = 1;
  uint64_t frame_completed_ = 0;
  bool residency_pressure_ = false;
  bool residency_adapter_queried_ = false;
  Microsoft::WRL::ComPtr<IDXGIAdapter3> residency_adapter_;
  // Event queries ending each in-flight frame, indexed by frame % kQueueFrames.
  Microsoft::WRL::ComPtr<ID3D11Query> frame_end_queries_[kQueueFrames];
  uint64_t frame_end_query_frames_[kQueueFrames] = {};
  Microsoft::WRL::ComPtr<ID3D11Query> idle_query_;
  // GPU time of each frame, only if telemetry is recorded.
  struct FrameTimestamps {
    Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
    Microsoft::WRL::ComPtr<ID3D11Query> begin;
    Microsoft::WRL::ComPtr<ID3D11Query> end;
    uint64_t telemetry_frame = 0;
    bool pending = false;
    // The queries are kept to be used again, the first phase_count are of the frame.
    struct Phase {
      Microsoft::WRL::ComPtr<ID3D11Query> begin;
      Microsoft::WRL::ComPtr<ID3D11Query> end;
      GpuTelemetry::GpuPhase phase;
    };
    std::vector<Phase> phases;
    size_t phase_count = 0;
    // Whether each pass of stencil transfers had any effect, kept in the same way.
    std::vector<Microsoft::WRL::ComPtr<ID3D11Query>> stencil_passes;
    size_t stencil_pass_count = 0;
  };
  // Returns SIZE_MAX if not measured.
  size_t BeginGpuPhase(GpuTelemetry::GpuPhase phase);
  void EndGpuPhase(size_t index);
  bool gpu_detail_phase_open_ = false;
  FrameTimestamps frame_timestamps_[kQueueFrames + 1];
  uint32_t frame_timestamps_index_ = 0;
  bool frame_timestamps_open_ = false;
  bool gpu_phase_open_ = false;

  std::unique_ptr<D3D11SharedMemory> shared_memory_;
  std::unique_ptr<D3D11PrimitiveProcessor> primitive_processor_;
  std::unique_ptr<D3D11TextureCache> texture_cache_;
  std::unique_ptr<D3D11PipelineCache> pipeline_cache_;
  std::unique_ptr<D3D11RenderTargetCache> render_target_cache_;

  // Guest draw state shadow, valid while guest_draw_state_valid_.
  bool guest_draw_state_valid_ = false;
  const D3D11PipelineCache::Pipeline* current_pipeline_ = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY current_topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ID3D11Buffer* current_index_buffer_ = nullptr;
  DXGI_FORMAT current_index_format_ = DXGI_FORMAT_UNKNOWN;
  uint32_t current_index_offset_ = 0;
  uint32_t current_stencil_ref_ = 0;
  std::array<float, 4> current_blend_factor_ = {};

  D3D11_VIEWPORT ff_viewport_ = {};
  D3D11_RECT ff_scissor_ = {};
  float ff_blend_factor_[4] = {};
  uint32_t ff_stencil_ref_ = 0;
  bool ff_viewport_update_needed_ = true;
  bool ff_scissor_update_needed_ = true;
  bool ff_blend_factor_update_needed_ = true;
  bool ff_stencil_ref_update_needed_ = true;

  // System shader constants.
  DxbcShaderTranslator::SystemConstants system_constants_;
  bool system_constants_dirty_ = true;
  // Float constant usage masks of the last draw call.
  uint64_t current_float_constant_map_vertex_[4] = {};
  uint64_t current_float_constant_map_pixel_[4] = {};

  // Dynamic constant buffers, one set per stage where the contents differ:
  // the vertex and pixel float constants are separate, system, bool/loop and
  // fetch constants are shared by both stages.
  struct ConstantBuffer {
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    uint32_t size = 0;
    bool up_to_date = false;
    // What was uploaded last. The guest writes the same constants again very often,
    // and mapping a buffer costs much more than the comparison.
    std::vector<uint8_t> uploaded;
    uint32_t uploaded_size = 0;
    // If cbuffer_ring_ is used, where it is there.
    uint32_t ring_offset = 0;
    uint32_t ring_size = 0;
  };
  // With partial binding of constant buffers (a feature of the Direct3D 11.1 runtime, also
  // available on the feature level 11_0), all constants are written one after another to a big
  // buffer, instead of the driver allocating a new copy of a small one every time.
  static constexpr uint32_t kConstantRingSize = 4 << 20;
  static constexpr uint32_t kConstantRingAlignment = 256;
  Microsoft::WRL::ComPtr<ID3D11Buffer> cbuffer_ring_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context_1_;
  uint32_t cbuffer_ring_position_ = 0;
  // Offsets bound to each stage, or UINT32_MAX if not known.
  enum ConstantStage : uint32_t {
    kConstantStageVertex,
    kConstantStageHull,
    kConstantStageDomain,
    kConstantStageGeometry,
    kConstantStagePixel,
    kConstantStageCompute,
    kConstantStageCount,
  };
  std::array<std::array<uint32_t, kCbufferCount>, kConstantStageCount> cbuffer_ring_bound_ = {};
  // After this, there's enough space for everything a draw may need.
  void ReserveConstantRing();
  void BindConstantRing(ConstantStage stage);
  bool UploadConstantBuffer(ConstantBuffer& cbuffer, const void* data, uint32_t size);
  ConstantBuffer cbuffer_system_;
  ConstantBuffer cbuffer_float_vertex_;
  ConstantBuffer cbuffer_float_pixel_;
  ConstantBuffer cbuffer_bool_loop_;
  ConstantBuffer cbuffer_fetch_;
  // MemExportComputeConstants and ResolveDownscaleConstants.
  ConstantBuffer cbuffer_compute_;
  std::vector<uint8_t> cbuffer_staging_;

  // Texture and sampler bindings of the last guest draw, per stage, to only set what
  // has changed. Only valid along with guest_draw_state_valid_: the runtime unbinds
  // the SRVs of resources being bound for writing, but everything that writes to
  // resources that guest draws read invalidates the state. A bound SRV is referenced
  // by the context, so another one can't be created at the same address.
  struct StageBindings {
    uint32_t srv_count = 0;
    uint32_t sampler_count = 0;
    std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> srvs = {};
    std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT> samplers = {};
  };
  std::vector<ID3D11ShaderResourceView*> srvs_scratch_;
  std::vector<ID3D11SamplerState*> samplers_scratch_;
  StageBindings bindings_vertex_;
  StageBindings bindings_domain_;
  StageBindings bindings_pixel_;

  // Occlusion queries: the guest has one active at a time; its result is
  // read back (waiting for the GPU) at the guest's end event, like on
  // Direct3D 12.
  struct ActiveOcclusionQuery {
    uint32_t sample_count_address = 0;
    bool valid = false;
  } active_occlusion_query_;
  Microsoft::WRL::ComPtr<ID3D11Query> occlusion_query_;
  bool occlusion_queries_available_ = false;
  void DisableHostOcclusionQueries();

  // Gamma ramps in one buffer: the 256-entry table (R10G10B10A2_UNORM view,
  // 256 elements) and after it the 128-entry PWL ramp (R16G16_UINT view,
  // 128 x 3 elements), like on Direct3D 12.
  Microsoft::WRL::ComPtr<ID3D11Buffer> gamma_ramp_buffer_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> gamma_ramp_table_srv_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> gamma_ramp_pwl_srv_;
  bool gamma_ramp_256_entry_table_up_to_date_ = false;
  bool gamma_ramp_pwl_up_to_date_ = false;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> apply_gamma_table_cs_;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> apply_gamma_pwl_cs_;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> apply_gamma_table_fxaa_luma_cs_;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> apply_gamma_pwl_fxaa_luma_cs_;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> fxaa_cs_;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> fxaa_extreme_cs_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> swap_constants_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> fxaa_sampler_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> fxaa_source_texture_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fxaa_source_srv_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> fxaa_source_uav_;
  uint32_t fxaa_source_width_ = 0;
  uint32_t fxaa_source_height_ = 0;
  // Host draws since the last swap, for the performance counters.
  uint64_t pending_draw_calls_ = 0;
  // Host viewports bounded by the bound render targets (d3d11_viewport_fit_targets).
  bool viewport_fit_targets_ = false;
  // The front buffer with its host swizzle applied (no SRV component mapping
  // on Direct3D 11), in the front buffer's format.
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> swap_swizzle_cs_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> swap_swizzle_texture_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> swap_swizzle_srv_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> swap_swizzle_uav_;
  uint32_t swap_swizzle_width_ = 0;
  uint32_t swap_swizzle_height_ = 0;
  DXGI_FORMAT swap_swizzle_format_ = DXGI_FORMAT_UNKNOWN;

  // Memory export and readback.
  std::vector<draw_util::MemExportRange> memexport_ranges_vertex_;
  std::vector<draw_util::MemExportRange> memexport_ranges_pixel_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> memexport_pixel_buffer_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> memexport_pixel_uav_;
  uint32_t memexport_pixel_buffer_size_ = 0;
  uint32_t memexport_pixel_base_ = 0;
  uint32_t memexport_pixel_length_ = 0;
  Microsoft::WRL::ComPtr<ID3D11Buffer> memexport_index_buffer_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> memexport_index_srv_16_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> memexport_index_srv_32_;
  uint32_t memexport_index_buffer_size_ = 0;
  uint32_t memexport_unsupported_logged_ = 0;

  ReadbackBufferMap memexport_readback_buffers_;
  ReadbackBufferMap resolve_readback_buffers_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> scheduled_readback_buffer_;
  uint32_t scheduled_readback_buffer_size_ = 0;
  // Unscaled address and length, sorted and not overlapping.
  std::vector<std::pair<uint32_t, uint32_t>> scheduled_readbacks_;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> resolve_downscale_cs_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> resolve_downscale_buffer_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> resolve_downscale_uav_;
  uint32_t resolve_downscale_buffer_size_ = 0;
};

}  // namespace rex::graphics::d3d11
