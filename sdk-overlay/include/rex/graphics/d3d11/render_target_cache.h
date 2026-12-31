/**
 * @file        graphics/d3d11/render_target_cache.h
 * @brief       Direct3D 11 (feature level 11_0) EDRAM render target cache.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * The transfer and dump key types are those of the Direct3D 12 render target
 * cache (originally from Xenia, Copyright 2021 Ben Vanik, BSD license).
 */

#pragma once

#include <array>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/graphics/d3d11/edram_tracker.h>
#include <rex/graphics/d3d11/edram_residency.h>
#include <rex/graphics/d3d11/optimizations.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/pipeline/render_target/cache.h>
#include <rex/graphics/pipeline/shader/interpreter.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/memory.h>
#include <rex/ui/d3d11/d3d11_api.h>

namespace rex::graphics::d3d11 {

class D3D11CommandProcessor;
class D3D11SharedMemory;
class D3D11TextureCache;

// The host render target (RTV / DSV) path of the EDRAM emulation for feature
// level 11_0. Rasterizer-ordered views are never needed.
//
// Which render target owns each of the 2048 EDRAM tiles, address wrapping and
// what has to be transferred is tracked by the common RenderTargetCache, the
// same way as for the other backends. This class creates the host textures and
// executes, on the GPU only:
// - Ownership transfers: rectangles drawn with pixel shaders reinterpreting the
//   bits of the previous owner in the format of the new one.
// - Resolves: compute shaders write the owners' contents to a buffer with the
//   EDRAM layout, and the resolve shaders shared with Direct3D 12 convert it to
//   the guest texture layout in the shared memory.
// - Resolve clears: host view clears when the whole host texture is cleared,
//   otherwise rectangles, as Direct3D 11 has no depth clears with rectangles.
//
// With the optimizations enabled, EdramTracker decides when, and whether, the transfers are
// done. Without them, they are done as soon as the owner changes, and nothing here depends on
// the tracker.
//
// Threading: GPU commands thread only, on the immediate context. Everything
// here that changes the context state calls
// D3D11CommandProcessor::InvalidateGuestDrawState.
class D3D11RenderTargetCache final : public RenderTargetCache, private EdramTracker::Executor {
 public:
  struct Statistics {
    uint64_t transfer_draws = 0;
    uint64_t transfers = 0;
    uint64_t transferred_tiles = 0;
    uint64_t resolve_copies = 0;
    uint64_t resolve_clears = 0;
    uint64_t dump_dispatches = 0;
    uint64_t dumps_skipped = 0;
    uint64_t resident_tiles_requested = 0;
    uint64_t resident_tiles_reused = 0;
    // Done without the EDRAM buffer.
    uint64_t resolves_direct = 0;
    // Not done, as the memory already has the same.
    uint64_t resolves_repeated = 0;
    uint64_t stencil_passes = 0;
    uint64_t stencil_passes_avoided = 0;
    uint64_t depth_transfer_draws = 0;
    uint64_t fill_draws = 0;
    uint64_t fill_whole_clears = 0;
    uint64_t render_targets_destroyed = 0;
    uint64_t render_targets_created = 0;
    uint64_t render_target_bytes = 0;
  };

  D3D11RenderTargetCache(const RegisterFile& register_file, const memory::Memory& memory,
                         uint32_t draw_resolution_scale_x, uint32_t draw_resolution_scale_y,
                         D3D11CommandProcessor& command_processor)
      : RenderTargetCache(register_file, memory, draw_resolution_scale_x, draw_resolution_scale_y),
        command_processor_(command_processor),
        memory_(memory),
        coverage_interpreter_(register_file, memory) {}
  ~D3D11RenderTargetCache() override;

  bool Initialize();
  void Shutdown(bool from_destructor = false);

  Path GetPath() const override { return Path::kHostRenderTargets; }

  // Performs the ownership transfers needed for the draw and binds the render
  // targets.
  bool Update(bool is_rasterization_done, reg::RB_DEPTHCONTROL normalized_depth_control,
              uint32_t normalized_color_mask, const Shader& vertex_shader) override;

  // Must be called for every rasterized draw after a successful update, right before setting
  // up the state for it, with everything that can fail done. Makes sure that the render
  // targets have the contents the draw needs. The viewport and the scissor are in host pixels.
  void PrepareDraw(const draw_util::ViewportInfo& viewport, const draw_util::Scissor& scissor,
                   reg::RB_DEPTHCONTROL normalized_depth_control, uint32_t normalized_color_mask,
                   const Shader& vertex_shader, const Shader* pixel_shader,
                   D3D11SharedMemory& shared_memory);

  // Performs the resolve to the shared memory according to the current register
  // values, and also clears the render targets if needed.
  // Something else than a resolve may have written to the guest memory on the GPU.
  void OnGuestMemoryWrittenByGpu() { done_resolves_.clear(); }

  bool Resolve(const memory::Memory& memory, D3D11SharedMemory& shared_memory,
               D3D11TextureCache& texture_cache, uint32_t& written_address_out,
               uint32_t& written_length_out);

  // Binds the render targets of the last successful update again, optionally
  // with an unordered access view for pixel shaders in the slot after the last
  // color render target.
  void BindRenderTargets(ID3D11UnorderedAccessView* pixel_shader_uav = nullptr);
  // Must be called after anything else has changed the output merger bindings.
  void InvalidateRenderTargetBindings() { are_bound_render_targets_valid_ = false; }

  bool msaa_2x_supported() const { return msaa_2x_supported_; }
  bool gamma_render_target_as_unorm16() const { return gamma_render_target_as_unorm16_; }
  // Using R16G16[B16A16]_SNORM, which are -1...1, not the needed -32...32.
  bool IsFixed16TruncatedToMinus1To1() const {
    return !REXCVAR_GET(snorm16_render_target_full_range);
  }
  bool depth_float24_round() const { return depth_float24_round_; }
  bool depth_float24_convert_in_pixel_shader() const {
    return depth_float24_convert_in_pixel_shader_;
  }

  const Statistics& statistics() const { return statistics_; }
  const Optimizations& optimizations() const { return optimizations_; }
  void SetMemoryPressure(bool pressure) { memory_pressure_ = pressure; }
  // Null if not used.
  const EdramTracker* tracker() const { return tracker_.get(); }
  void BeginFrame() override;
  uint64_t GetEdramBufferBytes() const {
    return uint64_t(xenos::kEdramSizeBytes) * draw_resolution_scale_x() * draw_resolution_scale_y();
  }
  // The smallest size of the render targets bound by the last update. Doesn't
  // change the values if none are bound.
  void GetBoundRenderTargetSize(uint32_t& width_out, uint32_t& height_out) const;

  DXGI_FORMAT GetColorResourceDXGIFormat(xenos::ColorRenderTargetFormat format) const;
  DXGI_FORMAT GetColorDrawDXGIFormat(xenos::ColorRenderTargetFormat format) const;
  DXGI_FORMAT GetColorOwnershipTransferDXGIFormat(xenos::ColorRenderTargetFormat format,
                                                  bool* is_integer_out = nullptr) const;
  static DXGI_FORMAT GetDepthResourceDXGIFormat(xenos::DepthRenderTargetFormat format);
  static DXGI_FORMAT GetDepthDSVDXGIFormat(xenos::DepthRenderTargetFormat format);
  static DXGI_FORMAT GetDepthSRVDepthDXGIFormat(xenos::DepthRenderTargetFormat format);
  static DXGI_FORMAT GetDepthSRVStencilDXGIFormat(xenos::DepthRenderTargetFormat format);

 protected:
  uint32_t GetMaxRenderTargetWidth() const override { return D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION; }
  uint32_t GetMaxRenderTargetHeight() const override {
    return D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  }

  RenderTarget* CreateRenderTarget(RenderTargetKey key) override;

  bool IsHostDepthEncodingDifferent(xenos::DepthRenderTargetFormat format) const override;
  bool IsGammaFormatHostStorageSeparate() const override;

 private:
  class D3D11RenderTarget final : public RenderTarget {
   public:
    D3D11RenderTarget(RenderTargetKey key) : RenderTarget(key) {}

    ID3D11RenderTargetView* rtv_draw() const { return rtv_draw_.Get(); }
    // Present when the formats are different for drawing and bit-exact loading
    // (for NaN pattern preservation across ownership transfers in
    // floating-point formats, and to distinguish between two -1
    // representations in snorm formats).
    ID3D11RenderTargetView* rtv_load() const {
      return rtv_load_separate_ ? rtv_load_separate_.Get() : rtv_draw_.Get();
    }
    ID3D11DepthStencilView* dsv() const { return dsv_.Get(); }
    // Color in the ownership transfer format, or depth.
    ID3D11ShaderResourceView* srv() const { return srv_.Get(); }
    ID3D11ShaderResourceView* srv_stencil() const { return srv_stencil_.Get(); }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }

    uint32_t temporary_sort_index() const { return temporary_sort_index_; }
    void SetTemporarySortIndex(uint32_t index) { temporary_sort_index_ = index; }

   private:
    friend class D3D11RenderTargetCache;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_draw_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_load_separate_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_stencil_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t temporary_sort_index_ = 0;
    EdramTracker::Target tracked_ = EdramTracker::kNone;
    uint64_t bytes_ = 0;
    uint64_t last_used_frame_ = 0;
    // Changed whenever the contents may be.
    uint64_t content_serial_ = 0;
  };

  enum TransferCBVRegister : uint32_t {
    kTransferCBVRegisterStencilMask,
    kTransferCBVRegisterAddress,
    kTransferCBVRegisterHostDepthAddress,
  };
  enum TransferSRVRegister : uint32_t {
    kTransferSRVRegisterColor,
    kTransferSRVRegisterDepth,
    kTransferSRVRegisterStencil,
    kTransferSRVRegisterHostDepth,
    kTransferSRVRegisterCount,
  };
  enum TransferBinding : uint32_t {
    // Changed 8 times per transfer.
    kTransferBindingStencilMaskConstant,
    kTransferBindingColorSRV,
    // Mutually exclusive with ColorSRV.
    kTransferBindingDepthSRV,
    // Mutually exclusive with ColorSRV.
    kTransferBindingStencilSRV,
    // May happen to be the same for different sources.
    kTransferBindingAddressConstant,
    kTransferBindingHostDepthSRV,
    kTransferBindingHostDepthAddressConstant,
    kTransferBindingCount,

    kTransferBindingStencilMaskConstantBit =
        uint32_t(1) << kTransferBindingStencilMaskConstant,
    kTransferBindingColorSRVBit = uint32_t(1) << kTransferBindingColorSRV,
    kTransferBindingDepthSRVBit = uint32_t(1) << kTransferBindingDepthSRV,
    kTransferBindingStencilSRVBit = uint32_t(1) << kTransferBindingStencilSRV,
    kTransferBindingAddressConstantBit = uint32_t(1)
                                                   << kTransferBindingAddressConstant,
    kTransferBindingHostDepthSRVBit = uint32_t(1)
                                                << kTransferBindingHostDepthSRV,
    kTransferBindingHostDepthAddressConstantBit =
        uint32_t(1) << kTransferBindingHostDepthAddressConstant,

    kTransferBindingsDescriptorMask =
        kTransferBindingColorSRVBit | kTransferBindingDepthSRVBit |
        kTransferBindingStencilSRVBit | kTransferBindingHostDepthSRVBit,
  };
  enum class TransferBindingSet {
    kColor,
    kDepth,
    kDepthStencil,
    kColorToStencilBit,
    kStencilToStencilBit,
    kColorAndHostDepth,
    kDepthAndHostDepth,
    kDepthStencilAndHostDepth,
    kCount,
  };
  static const uint32_t kTransferUsedBindings[size_t(TransferBindingSet::kCount)];
  enum class TransferMode : uint32_t {
    // 1 SRV (color texture), source constant.
    kColorToDepth,
    // 1 SRV (color texture), source constant.
    kColorToColor,

    // 1 or 2 SRVs (depth texture, stencil texture if SV_StencilRef is
    // supported), source constant.
    kDepthToDepth,
    // 2 SRVs (depth texture, stencil texture), source constant.
    kDepthToColor,

    // 1 SRV (color texture), mask constant (most frequently changed, 8 times
    // per transfer), source constant.
    kColorToStencilBit,
    // 1 SRV (stencil texture), mask constant, source constant.
    kDepthToStencilBit,

    // Two-source modes, using the host depth if it, when converted to the guest
    // format, matches what's in the owner source (not modified, keep host
    // precision), or the guest data otherwise (significantly modified, possibly
    // cleared). Stencil for SV_StencilRef is always taken from the guest
    // source.

    // 2 SRVs (color texture, host depth texture or buffer), source constant,
    // host depth source constant.
    kColorAndHostDepthToDepth,
    // When using different source and destination depth formats. 2 or 3 SRVs
    // (depth texture, stencil texture if SV_StencilRef is supported, host depth
    // texture or buffer), source constant, host depth source constant.
    kDepthAndHostDepthToDepth,

    kCount,
  };
  enum class TransferOutput {
    kColor,
    kDepth,
    // With this output, kTransferCBVRegisterStencilMask is used.
    kStencilBit,
  };
  struct TransferModeInfo {
    TransferOutput output;
    TransferBindingSet bindings_no_stencil_ref;
    TransferBindingSet bindings_with_stencil_ref;
  };
  static const TransferModeInfo kTransferModes[size_t(TransferMode::kCount)];

  union TransferShaderKey {
    uint32_t key;
    struct {
      xenos::MsaaSamples dest_msaa_samples : xenos::kMsaaSamplesBits;
      uint32_t dest_resource_format : xenos::kRenderTargetFormatBits;
      xenos::MsaaSamples source_msaa_samples : xenos::kMsaaSamplesBits;
      // Always 1x when host_depth_source_is_copy is true not to create the same
      // pipeline for different MSAA sample counts as it doesn't matter in this
      // case.
      xenos::MsaaSamples host_depth_source_msaa_samples : xenos::kMsaaSamplesBits;
      uint32_t source_resource_format : xenos::kRenderTargetFormatBits;
      // If host depth is also fetched, whether it's pre-copied to the EDRAM
      // buffer (but since it's just a scratch buffer, with tiles laid out
      // linearly with the same pitch as in the original render target; also no
      // swapping of 40-sample columns as opposed to the host render target -
      // this is done only for the color source).
      uint32_t host_depth_source_is_copy : 1;
      // For the stencil bit modes, collect the bits that are used in the whole area to the
      // UAV u0 instead of discarding the samples without the needed bit.
      uint32_t stencil_scan : 1;

      // Last bits because this affects the resource bindings - after sorting,
      // only change them as few times as possible. Depth buffers have an additional
      // stencil SRV.
      static_assert(size_t(TransferMode::kCount) <= (size_t(1) << 3));
      TransferMode mode : 3;
    };

    TransferShaderKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const TransferShaderKey& key) const {
        return std::hash<uint32_t>{}(key.key);
      }
    };
    bool operator==(const TransferShaderKey& other_key) const { return key == other_key.key; }
    bool operator!=(const TransferShaderKey& other_key) const { return !(*this == other_key); }
    bool operator<(const TransferShaderKey& other_key) const { return key < other_key.key; }
  };

  union TransferAddressConstant {
    uint32_t constant;
    struct {
      // All in tiles.
      uint32_t dest_pitch : xenos::kEdramPitchTilesBits;
      uint32_t source_pitch : xenos::kEdramPitchTilesBits;
      // Destination base in tiles minus source base in tiles (not vice versa
      // because this is a transform of the coordinate system, not addresses
      // themselves).
      // + 1 bit because this is a signed difference between two EDRAM bases.
      // 0 for host_depth_source_is_copy (ignored in this case anyway as
      // destination == source anyway).
      int32_t source_to_dest : xenos::kEdramBaseTilesBits + 1;
    };
    TransferAddressConstant() : constant(0) { static_assert_size(*this, sizeof(constant)); }
    bool operator==(const TransferAddressConstant& other_constant) const {
      return constant == other_constant.constant;
    }
    bool operator!=(const TransferAddressConstant& other_constant) const {
      return !(*this == other_constant);
    }
  };

  struct TransferInvocation {
    Transfer transfer;
    TransferShaderKey shader_key;
    // For stencil bits, the passes to do. With stencil reference output, for depth, zero if
    // only the depth is needed.
    uint8_t stencil_bits = UINT8_MAX;
    // For depth, whether only the stencil is needed, with stencil reference output.
    bool is_stencil_only = false;
    TransferInvocation(const Transfer& transfer, const TransferShaderKey& shader_key)
        : transfer(transfer), shader_key(shader_key) {}
    bool operator<(const TransferInvocation& other_invocation) const {
      // TODO(Triang3l): See if it may be better to sort by the source in the
      // first place, especially when reading the same data multiple times (like
      // to write the stencil bits after depth) for better read locality.
      // Sort by the shader key primarily to reduce pipeline state (context)
      // switches.
      if (shader_key != other_invocation.shader_key) {
        return shader_key < other_invocation.shader_key;
      }
      // Host depth render targets are changed rarely if they exist, won't save
      // many binding changes, ignore them for simplicity (their existence is
      // caught by the shader key change).
      assert_not_null(transfer.source);
      assert_not_null(other_invocation.transfer.source);
      uint32_t source_index =
          static_cast<const D3D11RenderTarget*>(transfer.source)->temporary_sort_index();
      uint32_t other_source_index =
          static_cast<const D3D11RenderTarget*>(other_invocation.transfer.source)
              ->temporary_sort_index();
      if (source_index != other_source_index) {
        return source_index < other_source_index;
      }
      if (stencil_bits != other_invocation.stencil_bits) {
        return stencil_bits < other_invocation.stencil_bits;
      }
      if (is_stencil_only != other_invocation.is_stencil_only) {
        return is_stencil_only;
      }
      return transfer.start_tiles < other_invocation.transfer.start_tiles;
    }
    bool CanBeMergedIntoOneDraw(const TransferInvocation& other_invocation) const {
      return shader_key == other_invocation.shader_key &&
             stencil_bits == other_invocation.stencil_bits &&
             is_stencil_only == other_invocation.is_stencil_only &&
             transfer.AreSourcesSame(other_invocation.transfer);
    }
  };

  union DumpPipelineKey {
    uint32_t key;
    struct {
      xenos::MsaaSamples msaa_samples : 2;
      uint32_t resource_format : 4;
      // Whether to exchange the halves of the tiles, which is how depth is different from color
      // in the EDRAM.
      uint32_t swap_columns : 1;
      // Last bit because this affects the resource bindings - after sorting,
      // only change them at most once. Depth buffers have an additional stencil SRV.
      uint32_t is_depth : 1;
    };

    DumpPipelineKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const DumpPipelineKey& key) const { return std::hash<uint32_t>{}(key.key); }
    };
    bool operator==(const DumpPipelineKey& other_key) const { return key == other_key.key; }
    bool operator!=(const DumpPipelineKey& other_key) const { return !(*this == other_key); }
    bool operator<(const DumpPipelineKey& other_key) const { return key < other_key.key; }

    xenos::ColorRenderTargetFormat GetColorFormat() const {
      assert_false(is_depth);
      return xenos::ColorRenderTargetFormat(resource_format);
    }
    xenos::DepthRenderTargetFormat GetDepthFormat() const {
      assert_true(is_depth);
      return xenos::DepthRenderTargetFormat(resource_format);
    }
  };

  union DumpOffsets {
    uint32_t offsets;
    struct {
      // May be beyond the EDRAM tile count in case of EDRAM addressing
      // wrapping, thus + 1 bit.
      uint32_t dispatch_first_tile : xenos::kEdramBaseTilesBits + 1;
      uint32_t source_base_tiles : xenos::kEdramBaseTilesBits;
    };
    DumpOffsets() : offsets(0) { static_assert_size(*this, sizeof(offsets)); }
    bool operator==(const DumpOffsets& other_offsets) const {
      return offsets == other_offsets.offsets;
    }
    bool operator!=(const DumpOffsets& other_offsets) const { return !(*this == other_offsets); }
  };

  union DumpPitches {
    uint32_t pitches;
    struct {
      // Both in tiles.
      uint32_t dest_pitch : xenos::kEdramPitchTilesBits;
      uint32_t source_pitch : xenos::kEdramPitchTilesBits;
    };
    DumpPitches() : pitches(0) { static_assert_size(*this, sizeof(pitches)); }
    bool operator==(const DumpPitches& other_pitches) const {
      return pitches == other_pitches.pitches;
    }
    bool operator!=(const DumpPitches& other_pitches) const { return !(*this == other_pitches); }
  };

  enum DumpCbuffer : uint32_t {
    kDumpCbufferOffsets,
    kDumpCbufferPitches,
    kDumpCbufferCount,
  };

  struct DumpInvocation {
    ResolveCopyDumpRectangle rectangle;
    DumpPipelineKey pipeline_key;
    ResolveCopyDumpRectangle::Dispatch dispatches[ResolveCopyDumpRectangle::kMaxDispatches]{};
    uint32_t dispatch_count = 0;
    DumpInvocation(const ResolveCopyDumpRectangle& rectangle, const DumpPipelineKey& pipeline_key)
        : rectangle(rectangle), pipeline_key(pipeline_key) {}
    bool operator<(const DumpInvocation& other_invocation) const {
      // Sort by the pipeline key primarily to reduce pipeline state (context)
      // switches.
      if (pipeline_key != other_invocation.pipeline_key) {
        return pipeline_key < other_invocation.pipeline_key;
      }
      assert_not_null(rectangle.render_target);
      uint32_t render_target_index =
          static_cast<const D3D11RenderTarget*>(rectangle.render_target)->temporary_sort_index();
      const ResolveCopyDumpRectangle& other_rectangle = other_invocation.rectangle;
      uint32_t other_render_target_index =
          static_cast<const D3D11RenderTarget*>(other_rectangle.render_target)
              ->temporary_sort_index();
      if (render_target_index != other_render_target_index) {
        return render_target_index < other_render_target_index;
      }
      if (rectangle.row_first != other_rectangle.row_first) {
        return rectangle.row_first < other_rectangle.row_first;
      }
      return rectangle.row_first_start < other_rectangle.row_first_start;
    }
  };

  // Shader generation (render_target_cache_shaders.cpp), writing shader model
  // 5.1 code to built_shader_.
  void BuildTransferShader(TransferShaderKey key);
  void BuildDumpShader(DumpPipelineKey key);

  // nullptr if failed to create.
  ID3D11PixelShader* GetOrCreateTransferShader(TransferShaderKey key);
  ID3D11ComputeShader* GetOrCreateDumpShader(DumpPipelineKey key);

  static uint32_t GetTransferShaderBindings(TransferMode mode, bool use_stencil_ref);

  // Do ownership transfers for render targets - each render target / vector may
  // be null / empty in case there's nothing to do for them.
  void PerformTransfersAndResolveClears(
      uint32_t render_target_count, RenderTarget* const* render_targets,
      const std::vector<Transfer>* render_target_transfers,
      const uint64_t* render_target_resolve_clear_values = nullptr,
      const Transfer::Rectangle* resolve_clear_rectangle = nullptr, bool depth_only = false);
  void BindTransferDestination(D3D11RenderTarget& dest);
  // Sorts and draws current_transfer_invocations_.
  void DrawTransferInvocations(D3D11RenderTarget& dest,
                               const Transfer::Rectangle* resolve_clear_rectangle);
  // Fills the rectangles in rectangle_vertices_, or everything.
  void Fill(D3D11RenderTarget& render_target, uint64_t clear_value, uint8_t aspects,
            bool is_whole);

  // The interface to the tracker.
  void CopyTiles(EdramTracker::Target dest, const std::vector<EdramTracker::Run>& runs) override;
  void FillTiles(EdramTracker::Target dest, const std::vector<EdramTracker::Run>& runs) override;
  // Adds the parts of the range before and after the base of the render target.
  template <typename F>
  static void ForEachRunPart(RenderTargetKey key, const EdramTracker::Run& run, F&& function);
  // Tells the tracker about what the common code has changed.
  void UpdateTrackedOwners();
  bool ResolveClearTracked(const draw_util::ResolveInfo& resolve_info);
  void DestroyUnusedRenderTargetsIfNeeded();
  bool IsTracing() const { return is_tracing_; }
  void StoreHostDepth(D3D11RenderTarget& render_target, const std::vector<Transfer>& transfers,
                      const Transfer::Rectangle* resolve_clear_rectangle);
  void ResolveClear(D3D11RenderTarget& render_target, uint64_t clear_value,
                    const Transfer::Rectangle& rectangle);

  // What a resolve was done with, to skip it if it would write the same again.
  struct DoneResolve {
    draw_util::ResolveCopyShaderConstants constants;
    draw_util::ResolveCopyShaderIndex shader = draw_util::ResolveCopyShaderIndex::kUnknown;
    const RenderTarget* source = nullptr;
    uint64_t content_serial = 0;
    uint32_t height_div_8 = 0;
    uint32_t extent_start = 0;
    uint32_t extent_length = 0;
  };
  std::vector<DoneResolve> done_resolves_;

  // For resolving from a render target without the EDRAM buffer.
  struct DirectResolve {
    ID3D11ComputeShader* shader = nullptr;
    D3D11RenderTarget* source = nullptr;
    // Like in resolve_direct.cs.hlsl.
    uint32_t source_offset[2] = {};
    uint32_t sample_map = 0;
    uint32_t padding = 0;
  };
  // Returns whether one render target has everything to be read, in the same layout, and there's
  // a shader for it.
  bool GetDirectResolve(const draw_util::ResolveInfo& resolve_info,
                        draw_util::ResolveCopyShaderIndex copy_shader, uint32_t dump_base,
                        uint32_t dump_row_length_used, uint32_t dump_rows, uint32_t dump_pitch,
                        DirectResolve& direct_out);

  // Writes contents of host render targets within rectangles from
  // ResolveInfo::GetCopyEdramTileSpan to edram_buffer_.
  // If contiguous_depth_ is set, they're written in the order of what they're going to be read
  // as, not of what they are.
  bool DumpRenderTargets(uint32_t dump_base, uint32_t dump_row_length_used, uint32_t dump_rows,
                         uint32_t dump_pitch, bool is_depth_read);

  // Common state for drawing rectangles here (the output merger and the pixel
  // shader state are set by the callers).
  void BeginRectangleDraws();
  // Ends drawing or dispatching here, unbinding render targets from shader
  // inputs, so they can be bound as outputs.
  void EndRectangleDraws();
  // Uploads positions in normalized device coordinates, and draws them. The
  // viewport is the maximum host render target size, for a power of two scale.
  void AppendRectangle(const Transfer::Rectangle& rectangle);
  uint32_t UploadRectangles(uint32_t& first_vertex_out);
  bool UploadConstants(ID3D11Buffer* buffer, const void* data, size_t size);
  void InvalidateResidentPixels(RenderTargetKey key, const EdramTracker::Rectangle& rectangle);

  D3D11CommandProcessor& command_processor_;

  Statistics statistics_;

  Optimizations optimizations_;
  std::unique_ptr<EdramTracker> tracker_;
  std::vector<D3D11RenderTarget*> tracked_render_targets_;
  uint64_t tracked_ownership_change_count_ = 0;
  const memory::Memory& memory_;
  ShaderInterpreter coverage_interpreter_;
  uint64_t frame_ = 0;
  bool memory_pressure_ = false;
  uint32_t trace_frames_remaining_ = 0;
  bool is_tracing_ = false;
  const char* trace_reason_ = "";
  // What edram_buffer_ has from the previous dumps.
  struct DumpedTile {
    const RenderTarget* render_target = nullptr;
    uint64_t content_serial = 0;
    bool swap_columns = false;
  };
  std::array<DumpedTile, xenos::kEdramTileCount> dumped_tiles_{};
  EdramResidency resident_edram_;
  // Four private dynamic buffers. Track the defined prefix since every
  // successful WRITE_DISCARD invalidates the rest of the buffer.
  struct CachedConstants {
    std::array<uint8_t, 64> bytes{};
    size_t size = 0;
  };
  std::array<CachedConstants, 4> cached_constants_{};

  bool contiguous_depth_ = true;
  bool use_stencil_reference_output_ = false;
  bool gamma_render_target_as_unorm16_ = false;
  bool depth_float24_round_ = false;
  bool depth_float24_convert_in_pixel_shader_ = false;
  bool msaa_2x_supported_ = false;
  bool depth_transfer_not_equal_test_ = false;

  // EDRAM-sized scratch buffer for:
  // - Guest render target data copied from host render targets during copying in
  //   resolves.
  // - Host float32 depth in ownership transfers when the host depth texture and
  //   the destination are the same.
  Microsoft::WRL::ComPtr<ID3D11Buffer> edram_buffer_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> edram_raw_srv_;
  // R32_UINT, R32G32_UINT, R32G32B32A32_UINT.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> edram_uint_srvs_[3];
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> edram_uint_uavs_[3];

  Microsoft::WRL::ComPtr<ID3D11ComputeShader>
      resolve_copy_shaders_[size_t(draw_util::ResolveCopyShaderIndex::kCount)];
  // By whether it's for copying the bits, whether the source is multisampled, and the format.
  // Null if not supported, or couldn't be created.
  enum class DirectSource { k8_8_8_8, k2_10_10_10, kUint2, kUint1, kD24S8, kCount };
  Microsoft::WRL::ComPtr<ID3D11ComputeShader>
      resolve_direct_shaders_[2][2][size_t(DirectSource::kCount)];
  Microsoft::WRL::ComPtr<ID3D11ComputeShader>
      host_depth_store_shaders_[size_t(xenos::MsaaSamples::k4X) + 1];

  // 16-byte and 48-byte dynamic constant buffers.
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_small_[3];
  // Immutable, for each of the passes of stencil transfers.
  Microsoft::WRL::ComPtr<ID3D11Buffer> stencil_bit_constants_[8];
  // For skipping the passes of the stencil bits that aren't used. Written by the scan of the
  // source, then checked by the vertex shader of the passes. Null if disabled.
  Microsoft::WRL::ComPtr<ID3D11Buffer> stencil_scan_buffer_;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> stencil_scan_uav_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> stencil_scan_srv_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> stencil_scan_vs_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_large_;

  // Rectangle drawing.
  static constexpr uint32_t kRectangleVertexBufferSize = 1024 * 1024;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> rectangle_vs_;
  Microsoft::WRL::ComPtr<ID3D11InputLayout> rectangle_input_layout_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> rectangle_vertex_buffer_;
  uint32_t rectangle_vertex_buffer_position_ = 0;
  std::vector<float> rectangle_vertices_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_state_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_disabled_state_;
  // Depth from the shader, also stencil if SV_StencilRef is used.
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_transfer_state_;
  // Only the depth, or only the stencil, with SV_StencilRef used.
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_only_transfer_state_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_only_fill_state_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> stencil_bit_states_[8];
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> stencil_clear_state_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_stencil_clear_state_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> clear_float_ps_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> clear_uint_ps_;

  std::unordered_map<TransferShaderKey, Microsoft::WRL::ComPtr<ID3D11PixelShader>,
                     TransferShaderKey::Hasher>
      transfer_shaders_;
  std::unordered_map<DumpPipelineKey, Microsoft::WRL::ComPtr<ID3D11ComputeShader>,
                     DumpPipelineKey::Hasher>
      dump_shaders_;

  RenderTarget* bound_render_targets_[1 + xenos::kMaxColorRenderTargets] = {};
  bool are_bound_render_targets_valid_ = false;

  // Temporary storage.
  std::vector<TransferInvocation> current_transfer_invocations_;
  std::vector<ResolveCopyDumpRectangle> dump_rectangles_;
  std::vector<DumpInvocation> dump_invocations_;
  std::vector<Transfer> clear_transfers_[2];
  std::vector<uint32_t> built_shader_;
  std::vector<uint32_t> converted_shader_;
};

}  // namespace rex::graphics::d3d11
