/**
 * @file        tests/gpu/backend_test.cpp
 * @brief       Executes synthetic Xenos command buffers through a GPU plugin backend.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * Everything goes through the same path as when running a title: PM4 packets in a
 * ring buffer, guest microcode, EDRAM, resolves, and readback to the guest memory.
 * No title content is needed.
 *
 * Usage:
 *   gpu_backend_test --test_backend=d3d11 --test_output=<directory> [any cvars]
 *     Runs all the scenes, checks what has a known correct result, and writes the
 *     resulting guest memory of each scene to a file for comparison.
 *   gpu_backend_test --test_compare=<reference directory>,<directory>
 *     Compares the results of two backends.
 *   gpu_backend_test --test_backend=d3d11 --test_window=100
 *     Presents frames to a window, with changes of its size and with the UI.
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory/utils.h>
#include <rex/runtime.h>
#include <rex/system/gpu_plugin.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/system/xmemory.h>
#include <rex/ui/graphics_provider.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/presenter.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context_sdl.h>

#if REX_PLATFORM_WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h.
#include <d3d10_1.h>
#include <d3d11.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#endif

#include "xenos_assembler.h"

REXCVAR_DEFINE_STRING(test_backend, "d3d11", "Test", "Backend to test");
REXCVAR_DEFINE_STRING(test_output, "", "Test", "Directory for the results");
REXCVAR_DEFINE_STRING(test_compare, "", "Test", "Two directories to compare");
REXCVAR_DEFINE_BOOL(test_compare_backends, false, "Test",
                    "Whether the compared directories are of different backends, for skipping the "
                    "scenes with a known difference");
REXCVAR_DEFINE_INT32(test_window, 0, "Test", "Present this many frames to a window instead");
REXCVAR_DEFINE_BOOL(test_overlay, false, "Test",
                    "With test_window, draw like overlays hooking IDXGISwapChain::Present do");
REXCVAR_DEFINE_INT32(test_draw_benchmark, 0, "Test",
                     "Measure the CPU time of submitting this many frames of 5000 draws instead");
REXCVAR_DEFINE_BOOL(test_draw_benchmark_profile, false, "Test",
                    "Sample what the GPU commands thread executes during the benchmark");
REXCVAR_DEFINE_INT32(test_transfer_benchmark, 0, "Test",
                     "Transfer between depth and color render targets in this many frames instead, "
                     "for measuring with --gpu_telemetry_json");
REXCVAR_DEFINE_STRING(test_shader_storage, "", "Test", "Directory for the persistent shader storage");
REXCVAR_DEFINE_INT32(test_frame_benchmark, 0, "Test",
                     "Repeat a frame using the EDRAM like Skate 2 does this many times instead. "
                     "Use with --gpu_telemetry_json for the results");
REXCVAR_DEFINE_INT32(test_random_steps, 60, "Test",
                     "Stop the random EDRAM scenes after this many operations, for finding the one "
                     "with a different result");
REXCVAR_DEFINE_INT32(test_random_seed, 0, "Test",
                     "Added to the seeds of the random EDRAM scenes, for testing with more of them");
REXCVAR_DEFINE_STRING(test_filter, "", "Test", "Only run the scenes containing this in the name");

using namespace rex;
using namespace rex::graphics;
using namespace rex::graphics::test;
using xenos::ColorFormat;
using xenos::ColorRenderTargetFormat;
using xenos::DepthRenderTargetFormat;
using xenos::Endian;
using xenos::MsaaSamples;
using xenos::PrimitiveType;
using xenos::TextureFormat;
using xenos::VertexFormat;

namespace {

int g_failure_count = 0;
int g_scene_failure_count = 0;
std::string g_scene;
// Draw resolution scale.
uint32_t g_scale = 1;

#define CHECK_SCENE(condition, ...)                                       \
  do {                                                                    \
    if (!(condition)) {                                                   \
      ++g_failure_count;                                                  \
      if (++g_scene_failure_count <= 5) {                                 \
        std::printf("  FAILED %s:%d: %s: ", g_scene.c_str(), __LINE__, #condition); \
        std::printf(__VA_ARGS__);                                         \
        std::printf("\n");                                                \
      }                                                                   \
    }                                                                     \
  } while (false)

constexpr uint32_t kColorInfoRegisters[] = {XE_GPU_REG_RB_COLOR_INFO, XE_GPU_REG_RB_COLOR1_INFO,
                                            XE_GPU_REG_RB_COLOR2_INFO, XE_GPU_REG_RB_COLOR3_INFO};
constexpr uint32_t kBlendControlRegisters[] = {
    XE_GPU_REG_RB_BLENDCONTROL0, XE_GPU_REG_RB_BLENDCONTROL1, XE_GPU_REG_RB_BLENDCONTROL2,
    XE_GPU_REG_RB_BLENDCONTROL3};

struct Vertex {
  float position[4];
  float attribute[4];
};

// Tiled 2D address of a pixel, from the public documentation of the Xenos texture
// tiling (XGAddress2DTiledOffset).
uint32_t GetTiledOffset(uint32_t x, uint32_t y, uint32_t pitch, uint32_t bytes_log2) {
  pitch = rex::align(pitch, UINT32_C(32));
  uint32_t macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (bytes_log2 + 7);
  uint32_t micro = ((x & 7) + ((y & 6) << 2)) << bytes_log2;
  uint32_t offset = macro + ((micro & ~UINT32_C(15)) << 1) + (micro & 15) +
                    ((y & 8) << (3 + bytes_log2)) + ((y & 1) << 4);
  return ((offset & ~UINT32_C(511)) << 3) + ((offset & 448) << 2) + (offset & 63) +
         ((y & 16) << 7) + ((((((y & 8) >> 2) + (x >> 3)) & 3)) << 6);
}

class Gpu {
 public:
  bool Initialize(const std::string& backend, ui::WindowedAppContext* app_context = nullptr) {
    graphics_ = nullptr;
    std::unique_ptr<system::IGraphicsSystem> graphics = system::LoadGpuPlugin("xenos", backend);
    if (!graphics) {
      return false;
    }
    graphics_ = graphics.get();
    // Offscreen presentation if there's no context.
    if (XFAILED(graphics->SetupPresentation(app_context))) {
      std::printf("Failed to set up presentation\n");
      return false;
    }
    runtime_ = std::make_unique<Runtime>(std::filesystem::path());
    RuntimeConfig config;
    config.graphics = std::move(graphics);
    if (XFAILED(runtime_->Setup(std::move(config)))) {
      std::printf("Failed to set up the runtime\n");
      return false;
    }
    ring_ = Allocate(UINT32_C(1) << kRingSizeLog2, 4096);
    fence_ = Allocate(64, 64);
    graphics_->InitializeRingBuffer(Physical(ring_), kRingSizeLog2 - 3);
    // Not of a scene.
    scene_allocations_.clear();
    return true;
  }

  void Shutdown() {
    if (runtime_) {
      runtime_->Shutdown();
      runtime_.reset();
    }
  }

  memory::Memory& memory() { return *runtime_->memory(); }
  system::IGraphicsSystem& graphics() { return *graphics_; }

  uint32_t Allocate(uint32_t size, uint32_t alignment = 4096) {
    uint32_t address =
        memory().SystemHeapAlloc(size, alignment, memory::kSystemHeapPhysical);
    if (!address) {
      std::printf("Out of guest memory\n");
      std::exit(2);
    }
    std::memset(memory().TranslateVirtual(address), 0, size);
    scene_allocations_.push_back(address);
    return address;
  }
  // Everything must have been executed.
  void FreeSceneAllocations() {
    for (uint32_t address : scene_allocations_) {
      memory().SystemHeapFree(address);
    }
    scene_allocations_.clear();
  }
  static uint32_t Physical(uint32_t address) {
    // Not just a mask, there's an offset in the 0xE0000000 range.
    return Runtime::instance()->memory()->GetPhysicalAddress(address);
  }

  // CPU writes must go through the virtual addresses for the invalidation of what
  // the GPU has.
  void Write32(uint32_t address, uint32_t value) {
    memory::store_and_swap<uint32_t>(memory().TranslateVirtual(address), value);
  }
  void WriteFloats(uint32_t address, const float* values, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      uint32_t bits;
      std::memcpy(&bits, &values[i], sizeof(bits));
      Write32(address + uint32_t(i) * 4, bits);
    }
  }
  uint32_t Read32(uint32_t address) {
    return memory::load_and_swap<uint32_t>(memory().TranslateVirtual(address));
  }

  uint32_t AllocateVertices(const std::vector<Vertex>& vertices) {
    uint32_t address = Allocate(uint32_t(vertices.size() * sizeof(Vertex)), 256);
    WriteFloats(address, vertices[0].position, vertices.size() * 8);
    return address;
  }

  // Command buffer building.
  void Packet3(uint32_t opcode, const std::vector<uint32_t>& data) {
    commands_.push_back((UINT32_C(3) << 30) | (uint32_t(data.size() - 1) << 16) | (opcode << 8));
    commands_.insert(commands_.end(), data.begin(), data.end());
  }
  void SetRegister(uint32_t index, uint32_t value) {
    commands_.push_back(index);
    commands_.push_back(value);
  }
  void SetRegister(uint32_t index, float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    SetRegister(index, bits);
  }
  template <typename T>
  void SetRegister(const T& reg) {
    SetRegister(uint32_t(T::register_index), reg.value);
  }
  void SetConstants(uint32_t first, const std::vector<float>& values) {
    for (size_t i = 0; i < values.size(); ++i) {
      SetRegister(XE_GPU_REG_SHADER_CONSTANT_000_X + first * 4 + uint32_t(i), values[i]);
    }
  }
  void SetShader(xenos::ShaderType type, const std::vector<uint32_t>& ucode) {
    std::vector<uint32_t> data = {uint32_t(type), uint32_t(ucode.size())};
    data.insert(data.end(), ucode.begin(), ucode.end());
    Packet3(xenos::PM4_IM_LOAD_IMMEDIATE, data);
  }
  void SetVertexFetch(uint32_t index, uint32_t address, uint32_t size_bytes,
                      Endian endian = Endian::k8in32) {
    xenos::xe_gpu_vertex_fetch_t fetch;
    std::memset(&fetch, 0, sizeof(fetch));
    fetch.type = xenos::FetchConstantType::kVertex;
    fetch.address = Physical(address) >> 2;
    fetch.endian = endian;
    fetch.size = size_bytes >> 2;
    SetRegister(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + index * 2, fetch.dword_0);
    SetRegister(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + index * 2 + 1, fetch.dword_1);
  }
  void SetTextureFetch(uint32_t index, const xenos::xe_gpu_texture_fetch_t& fetch) {
    const uint32_t* dwords = &fetch.dword_0;
    for (uint32_t i = 0; i < 6; ++i) {
      SetRegister(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + index * 6 + i, dwords[i]);
    }
  }
  static xenos::xe_gpu_texture_fetch_t MakeTextureFetch(uint32_t address, uint32_t width,
                                                        uint32_t height, TextureFormat format,
                                                        bool tiled, Endian endian,
                                                        bool linear_filter = false) {
    xenos::xe_gpu_texture_fetch_t fetch;
    std::memset(&fetch, 0, sizeof(fetch));
    fetch.type = xenos::FetchConstantType::kTexture;
    fetch.clamp_x = xenos::ClampMode::kClampToEdge;
    fetch.clamp_y = xenos::ClampMode::kClampToEdge;
    fetch.pitch = rex::align(width, UINT32_C(32)) >> 5;
    fetch.tiled = tiled;
    fetch.format = format;
    fetch.endianness = endian;
    fetch.base_address = Physical(address) >> 12;
    fetch.size_2d.width = width - 1;
    fetch.size_2d.height = height - 1;
    fetch.swizzle = xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA;
    fetch.mag_filter = linear_filter ? xenos::TextureFilter::kLinear : xenos::TextureFilter::kPoint;
    fetch.min_filter = fetch.mag_filter;
    fetch.mip_filter = xenos::TextureFilter::kBaseMap;
    fetch.dimension = xenos::DataDimension::k2DOrStacked;
    return fetch;
  }

  void ResetState() {
    for (uint32_t i = 0x2000; i < 0x2400; ++i) {
      SetRegister(i, UINT32_C(0));
    }
    for (uint32_t i = XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0;
         i <= XE_GPU_REG_SHADER_CONSTANT_FETCH_31_5; ++i) {
      SetRegister(i, UINT32_C(0));
    }
    SetRegister(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR, (UINT32_C(8191) << 16) | 8191);
    SetRegister(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR, (UINT32_C(8191) << 16) | 8191);
    SetRegister(XE_GPU_REG_VGT_MAX_VTX_INDX, UINT32_C(0xFFFFFF));
    SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0xF));
    for (uint32_t index : kBlendControlRegisters) {
      SetRegister(index, UINT32_C(0x00010001));
    }
    reg::PA_CL_VTE_CNTL vte = {};
    vte.vport_x_scale_ena = vte.vport_x_offset_ena = vte.vport_y_scale_ena =
        vte.vport_y_offset_ena = vte.vport_z_scale_ena = vte.vport_z_offset_ena = 1;
    vte.vtx_w0_fmt = 1;
    SetRegister(vte);
    reg::PA_CL_CLIP_CNTL clip = {};
    clip.dx_clip_space_def = 1;
    SetRegister(clip);
    reg::PA_SU_VTX_CNTL vertex_control = {};
    vertex_control.pix_center = xenos::PixelCenter::kOGLHalf;
    SetRegister(vertex_control);
    reg::RB_MODECONTROL mode = {};
    mode.edram_mode = xenos::EdramMode::kColorDepth;
    SetRegister(mode);
    reg::SQ_PROGRAM_CNTL program = {};
    program.vs_num_reg = 7;
    program.ps_num_reg = 7;
    program.vs_resource = 1;
    program.ps_resource = 1;
    SetRegister(program);
    reg::SQ_PS_CONST pixel_constants = {};
    pixel_constants.base = 256;
    pixel_constants.size = 255;
    SetRegister(pixel_constants);
    SetRegister(XE_GPU_REG_PA_SU_POINT_MINMAX, UINT32_C(0xFFFF0000));
    // Alpha test always passing.
    SetRegister(XE_GPU_REG_RB_COLORCONTROL, UINT32_C(7));
    SetRegister(XE_GPU_REG_RB_STENCILREFMASK, UINT32_C(0x00FFFF00));
    SetRegister(XE_GPU_REG_RB_STENCILREFMASK_BF, UINT32_C(0x00FFFF00));
  }

  void SetSurface(uint32_t pitch, MsaaSamples msaa = MsaaSamples::k1X) {
    reg::RB_SURFACE_INFO info = {};
    info.surface_pitch = pitch;
    info.msaa_samples = msaa;
    SetRegister(info);
  }
  void SetViewport(float width, float height) {
    SetRegister(XE_GPU_REG_PA_CL_VPORT_XSCALE, width * 0.5f);
    SetRegister(XE_GPU_REG_PA_CL_VPORT_XOFFSET, width * 0.5f);
    SetRegister(XE_GPU_REG_PA_CL_VPORT_YSCALE, height * -0.5f);
    SetRegister(XE_GPU_REG_PA_CL_VPORT_YOFFSET, height * 0.5f);
    SetRegister(XE_GPU_REG_PA_CL_VPORT_ZSCALE, 1.0f);
    SetRegister(XE_GPU_REG_PA_CL_VPORT_ZOFFSET, 0.0f);
  }
  void SetScissor(uint32_t left, uint32_t top, uint32_t right, uint32_t bottom) {
    SetRegister(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL, left | (top << 16) | (UINT32_C(1) << 31));
    SetRegister(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR, right | (bottom << 16));
  }
  void SetColorTarget(uint32_t index, uint32_t base_tiles, ColorRenderTargetFormat format) {
    reg::RB_COLOR_INFO info = {};
    info.color_base = base_tiles;
    info.color_format = format;
    SetRegister(kColorInfoRegisters[index], info.value);
  }
  void SetDepthTarget(uint32_t base_tiles, DepthRenderTargetFormat format) {
    reg::RB_DEPTH_INFO info = {};
    info.depth_base = base_tiles;
    info.depth_format = format;
    SetRegister(info);
  }
  void SetDepthControl(bool test, bool write, xenos::CompareFunction function) {
    reg::RB_DEPTHCONTROL control = {};
    control.z_enable = test;
    control.z_write_enable = write;
    control.zfunc = function;
    SetRegister(control);
  }

  void Draw(PrimitiveType type, uint32_t count) {
    reg::VGT_DRAW_INITIATOR initiator = {};
    initiator.prim_type = type;
    initiator.source_select = xenos::SourceSelect::kAutoIndex;
    initiator.num_indices = count;
    Packet3(xenos::PM4_DRAW_INDX_2, {initiator.value});
  }
  void DrawIndexed(PrimitiveType type, uint32_t count, uint32_t address, bool is_32_bit,
                   Endian endian) {
    reg::VGT_DRAW_INITIATOR initiator = {};
    initiator.prim_type = type;
    initiator.source_select = xenos::SourceSelect::kDMA;
    initiator.index_size = is_32_bit ? xenos::IndexFormat::kInt32 : xenos::IndexFormat::kInt16;
    initiator.num_indices = count;
    reg::VGT_DMA_SIZE size = {};
    size.num_words = count;
    size.swap_mode = endian;
    Packet3(xenos::PM4_DRAW_INDX_2, {initiator.value, Physical(address), size.value});
  }

  struct ResolveOptions {
    uint32_t source = 0;  // 4 for depth.
    xenos::CopySampleSelect sample_select = xenos::CopySampleSelect::k0;
    bool clear_color = false;
    bool clear_depth = false;
    uint32_t clear_color_value = 0;
    uint32_t clear_color_value_low = 0;
    uint32_t clear_depth_value = 0;
    // Whether only the clearing is needed.
    bool clear_only = false;
    uint32_t left = 0, top = 0;
  };
  // Copies [left, left + width) x [top, top + height) to the beginning of the texture.
  void Resolve(uint32_t dest_address, uint32_t dest_pitch, uint32_t dest_height, uint32_t width,
               uint32_t height, ColorFormat format, const ResolveOptions& options) {
    uint32_t vertices = Allocate(6 * sizeof(float), 32);
    float left = float(options.left), top = float(options.top);
    float right = left + float(width), bottom = top + float(height);
    const float positions[] = {left, top, right, top, right, bottom};
    WriteFloats(vertices, positions, 6);
    // Overwriting the fetch constant 0 of the draws, which is set for each draw.
    SetVertexFetch(0, vertices, sizeof(positions));
    reg::RB_MODECONTROL mode = {};
    mode.edram_mode = xenos::EdramMode::kCopy;
    SetRegister(mode);
    reg::RB_COPY_CONTROL control = {};
    control.copy_src_select = options.source;
    control.copy_sample_select = options.sample_select;
    control.color_clear_enable = options.clear_color;
    control.depth_clear_enable = options.clear_depth;
    control.copy_command =
        options.source >= 4 ? xenos::CopyCommand::kRaw : xenos::CopyCommand::kConvert;
    SetRegister(control);
    SetRegister(XE_GPU_REG_RB_COPY_DEST_BASE, options.clear_only ? 0 : Physical(dest_address));
    reg::RB_COPY_DEST_PITCH pitch = {};
    pitch.copy_dest_pitch = options.clear_only ? 0 : dest_pitch;
    pitch.copy_dest_height = options.clear_only ? 0 : dest_height;
    SetRegister(pitch);
    reg::RB_COPY_DEST_INFO info = {};
    info.copy_dest_endian = xenos::Endian128::k8in32;
    info.copy_dest_format = format;
    info.copy_dest_number = (format == ColorFormat::k_16_16_16_16_FLOAT ||
                             format == ColorFormat::k_32_FLOAT ||
                             format == ColorFormat::k_16_16_FLOAT ||
                             format == ColorFormat::k_32_32_FLOAT)
                                ? xenos::SurfaceNumberFormat::kFloat
                                : xenos::SurfaceNumberFormat::kUnsignedRepeatingFraction;
    SetRegister(info);
    SetRegister(XE_GPU_REG_RB_COLOR_CLEAR, options.clear_color_value);
    SetRegister(XE_GPU_REG_RB_COLOR_CLEAR_LO, options.clear_color_value_low);
    SetRegister(XE_GPU_REG_RB_DEPTH_CLEAR, options.clear_depth_value);
    Draw(PrimitiveType::kRectangleList, 3);
    mode.edram_mode = xenos::EdramMode::kColorDepth;
    SetRegister(mode);
  }
  void Clear(uint32_t width, uint32_t height, uint32_t color, uint32_t depth) {
    ResolveOptions options;
    options.clear_only = true;
    options.clear_color = true;
    options.clear_depth = true;
    options.clear_color_value = color;
    options.clear_color_value_low = color;
    options.clear_depth_value = depth;
    Resolve(0, 0, 0, width, height, ColorFormat::k_8_8_8_8, options);
  }

  // Several registers of the same kind, the way the guest's Direct3D writes them:
  // 0 is for the float constants, 1 for the fetch constants.
  void SetConstantRange(uint32_t kind, uint32_t first_dword, const std::vector<uint32_t>& values) {
    std::vector<uint32_t> data = {(kind << 16) | first_dword};
    data.insert(data.end(), values.begin(), values.end());
    Packet3(xenos::PM4_SET_CONSTANT, data);
  }

  std::vector<uint32_t> TakeCommands() { return std::move(commands_); }
  void SetCommands(const std::vector<uint32_t>& commands) { commands_ = commands; }

  // Executes everything recorded and waits for the fence. Returns the milliseconds taken.
  double Submit() {
    ++fence_value_;
    Packet3(xenos::PM4_EVENT_WRITE_SHD,
            {0, Physical(fence_) | uint32_t(Endian::k8in32), fence_value_});
    constexpr uint32_t kRingDwords = (UINT32_C(1) << kRingSizeLog2) >> 2;
    // Through an indirect buffer, to not depend on the size of the ring.
    uint32_t indirect = Allocate(uint32_t(commands_.size() * 4), 4096);
    for (size_t i = 0; i < commands_.size(); ++i) {
      Write32(indirect + uint32_t(i) * 4, commands_[i]);
    }
    const uint32_t packet[] = {
        (UINT32_C(3) << 30) | (UINT32_C(1) << 16) | (uint32_t(xenos::PM4_INDIRECT_BUFFER) << 8),
        Physical(indirect), uint32_t(commands_.size())};
    commands_.clear();
    for (uint32_t dword : packet) {
      Write32(ring_ + write_pointer_ * 4, dword);
      write_pointer_ = (write_pointer_ + 1) % kRingDwords;
    }
    // CP_RB_WPTR.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    auto start = std::chrono::steady_clock::now();
    WriteGpuRegister(0x01C5, write_pointer_);
    while (memory::load_and_swap<uint32_t>(memory().TranslatePhysical(Physical(fence_))) !=
           fence_value_) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      if (std::chrono::steady_clock::now() - start > std::chrono::seconds(120)) {
        std::printf("Timed out waiting for the GPU\n");
        std::fflush(stdout);
        std::_Exit(3);
      }
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  }
  void WriteGpuRegister(uint32_t index, uint32_t value) {
    // Mapped by the graphics system.
    auto* range = memory().LookupVirtualMappedRange(0x7FC80000 + index * 4);
    range->write(nullptr, range->callback_context, 0x7FC80000 + index * 4, value);
  }

 private:
  static constexpr uint32_t kRingSizeLog2 = 16;

  system::IGraphicsSystem* graphics_ = nullptr;
  std::unique_ptr<Runtime> runtime_;
  uint32_t ring_ = 0;
  uint32_t fence_ = 0;
  uint32_t fence_value_ = 0;
  uint32_t write_pointer_ = 0;
  std::vector<uint32_t> commands_;
  std::vector<uint32_t> scene_allocations_;
};

//
// Shaders.
//

// Position and one interpolator from the fetch constant 0.
std::vector<uint32_t> PassthroughVertexShader() {
  XenosAssembler a;
  a.VertexFetch(1, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 0);
  a.VertexFetch(2, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 4);
  a.Alloc(ucode::AllocType::kVsPosition, 1);
  a.MovExport(XenosAssembler::Export::kVSPosition, R(1));
  a.Alloc(ucode::AllocType::kVsInterpolators, 1);
  a.MovExport(XenosAssembler::Export::kVSInterpolator0, R(2));
  return a.Assemble();
}
std::vector<uint32_t> InterpolatorPixelShader(uint32_t color_count = 1) {
  XenosAssembler a;
  a.Alloc(ucode::AllocType::kPsColors, color_count);
  for (uint32_t i = 0; i < color_count; ++i) {
    a.MovExport(XenosAssembler::Export(uint32_t(XenosAssembler::Export::kPSColor0) + i), R(0));
  }
  return a.Assemble();
}
std::vector<uint32_t> TexturePixelShader(uint32_t fetch_constant) {
  XenosAssembler a;
  a.TextureFetch2D(1, 0, fetch_constant);
  a.Alloc(ucode::AllocType::kPsColors, 1);
  a.MovExport(XenosAssembler::Export::kPSColor0, R(1));
  return a.Assemble();
}

// Clip space rectangle as a rectangle list (top left, top right, bottom left).
std::vector<Vertex> Rectangle(float x0, float y0, float x1, float y1, float z,
                              const std::array<float, 4>& a00, const std::array<float, 4>& a10,
                              const std::array<float, 4>& a01) {
  auto vertex = [z](float x, float y, const std::array<float, 4>& a) {
    return Vertex{{x, y, z, 1.0f}, {a[0], a[1], a[2], a[3]}};
  };
  return {vertex(x0, y0, a00), vertex(x1, y0, a10), vertex(x0, y1, a01)};
}
std::vector<Vertex> SolidRectangle(float x0, float y0, float x1, float y1, float z,
                                   const std::array<float, 4>& color) {
  return Rectangle(x0, y0, x1, y1, z, color, color, color);
}
constexpr std::array<float, 4> kRed = {1.0f, 0.0f, 0.0f, 1.0f};
constexpr std::array<float, 4> kGreen = {0.0f, 1.0f, 0.0f, 1.0f};
constexpr std::array<float, 4> kBlue = {0.0f, 0.0f, 1.0f, 1.0f};

struct Output {
  uint32_t address;
  uint32_t size;
};
using Outputs = std::vector<Output>;

void DrawVertices(Gpu& gpu, PrimitiveType type, const std::vector<Vertex>& vertices) {
  uint32_t address = gpu.AllocateVertices(vertices);
  gpu.SetVertexFetch(0, address, uint32_t(vertices.size() * sizeof(Vertex)));
  gpu.Draw(type, uint32_t(vertices.size()));
}

// 256x256 with a color and a depth buffer, both cleared.
constexpr uint32_t kSize = 256;
constexpr uint32_t kDepthBase = 1024;
void BeginScene(Gpu& gpu, MsaaSamples msaa = MsaaSamples::k1X,
                ColorRenderTargetFormat color_format = ColorRenderTargetFormat::k_8_8_8_8,
                DepthRenderTargetFormat depth_format = DepthRenderTargetFormat::kD24S8,
                uint32_t clear_depth = 0xFFFFFF00) {
  gpu.ResetState();
  gpu.SetSurface(kSize, msaa);
  gpu.SetViewport(float(kSize), float(kSize));
  gpu.SetScissor(0, 0, kSize, kSize);
  gpu.SetColorTarget(0, 0, color_format);
  gpu.SetDepthTarget(kDepthBase, depth_format);
  gpu.Clear(kSize, kSize, 0, clear_depth);
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
}
Output ResolveColor(Gpu& gpu, ColorFormat format = ColorFormat::k_8_8_8_8,
                    uint32_t bytes_per_pixel = 4,
                    xenos::CopySampleSelect sample_select = xenos::CopySampleSelect::k0,
                    uint32_t source = 0) {
  uint32_t size = kSize * kSize * bytes_per_pixel;
  uint32_t address = gpu.Allocate(size);
  Gpu::ResolveOptions options;
  options.source = source;
  options.sample_select = sample_select;
  gpu.Resolve(address, kSize, kSize, kSize, kSize, format, options);
  return {address, size};
}
uint32_t ReadPixel(Gpu& gpu, const Output& output, uint32_t x, uint32_t y) {
  return gpu.Read32(output.address + GetTiledOffset(x, y, kSize, 2));
}

//
// Scenes.
//

// 8_8_8_8 is ABGR in 32 bits: red in the lowest byte.
constexpr uint32_t kRed8 = 0xFF0000FF;
constexpr uint32_t kGreen8 = 0xFF00FF00;
constexpr uint32_t kBlue8 = 0xFFFF0000;

Outputs SceneClear(Gpu& gpu) {
  gpu.ResetState();
  gpu.SetSurface(kSize);
  gpu.SetScissor(0, 0, kSize, kSize);
  gpu.SetColorTarget(0, 0, ColorRenderTargetFormat::k_8_8_8_8);
  gpu.SetDepthTarget(kDepthBase, DepthRenderTargetFormat::kD24S8);
  gpu.Clear(kSize, kSize, 0x80402010, 0x12345678);
  Output color = ResolveColor(gpu);
  Output depth = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, xenos::CopySampleSelect::k0, 4);
  gpu.Submit();
  for (uint32_t i = 0; i < kSize; i += 37) {
    CHECK_SCENE(ReadPixel(gpu, color, i, 255 - i) == 0x80402010, "%08X",
                ReadPixel(gpu, color, i, 255 - i));
    CHECK_SCENE(ReadPixel(gpu, depth, i, 255 - i) == 0x12345678, "%08X",
                ReadPixel(gpu, depth, i, 255 - i));
  }
  return {color, depth};
}

Outputs SceneRectangles(Gpu& gpu) {
  BeginScene(gpu);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed, kGreen, kBlue));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.5f, 0.5f, 0.5f, -0.5f, 0.5f, kBlue));
  Output color = ResolveColor(gpu);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, color, 64, 64) == kBlue8, "%08X", ReadPixel(gpu, color, 64, 64));
  CHECK_SCENE(ReadPixel(gpu, color, 191, 191) == kBlue8, "%08X", ReadPixel(gpu, color, 191, 191));
  CHECK_SCENE(ReadPixel(gpu, color, 63, 64) != kBlue8, "inside");
  CHECK_SCENE((ReadPixel(gpu, color, 0, 0) & 0xFF) >= 0xFD, "%08X", ReadPixel(gpu, color, 0, 0));
  return {color};
}

Outputs ScenePrimitiveTypes(Gpu& gpu) {
  BeginScene(gpu);
  auto v = [](float x, float y, const std::array<float, 4>& c) {
    return Vertex{{x, y, 0.5f, 1.0f}, {c[0], c[1], c[2], c[3]}};
  };
  DrawVertices(gpu, PrimitiveType::kTriangleList,
               {v(-1.0f, 1.0f, kRed), v(-0.5f, 1.0f, kGreen), v(-1.0f, 0.5f, kBlue)});
  DrawVertices(gpu, PrimitiveType::kTriangleStrip,
               {v(-0.4f, 1.0f, kRed), v(0.0f, 1.0f, kGreen), v(-0.4f, 0.5f, kBlue),
                v(0.0f, 0.5f, kRed)});
  DrawVertices(gpu, PrimitiveType::kTriangleFan,
               {v(0.1f, 1.0f, kRed), v(0.5f, 1.0f, kGreen), v(0.5f, 0.5f, kBlue),
                v(0.1f, 0.5f, kRed)});
  DrawVertices(gpu, PrimitiveType::kQuadList,
               {v(0.6f, 1.0f, kRed), v(1.0f, 1.0f, kGreen), v(1.0f, 0.5f, kBlue),
                v(0.6f, 0.5f, kRed)});
  DrawVertices(gpu, PrimitiveType::kLineList,
               {v(-0.9f, 0.3f, kRed), v(-0.2f, 0.1f, kGreen), v(-0.9f, 0.1f, kBlue),
                v(-0.2f, 0.1f, kRed)});
  DrawVertices(gpu, PrimitiveType::kLineLoop,
               {v(0.2f, 0.3f, kRed), v(0.9f, 0.3f, kGreen), v(0.9f, 0.1f, kBlue),
                v(0.2f, 0.1f, kRed)});
  reg::PA_SU_POINT_SIZE point_size = {};
  // Radius in 1/16 of a pixel.
  point_size.width = 8 * 16;
  point_size.height = 4 * 16;
  gpu.SetRegister(point_size);
  DrawVertices(gpu, PrimitiveType::kPointList, {v(-0.5f, -0.5f, kRed), v(0.5f, -0.5f, kGreen)});
  Output color = ResolveColor(gpu);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, color, 64, 192) == kRed8, "%08X", ReadPixel(gpu, color, 64, 192));
  CHECK_SCENE(ReadPixel(gpu, color, 192, 192) == kGreen8, "%08X", ReadPixel(gpu, color, 192, 192));
  CHECK_SCENE(ReadPixel(gpu, color, 192, 200) == 0, "%08X", ReadPixel(gpu, color, 192, 200));
  CHECK_SCENE(ReadPixel(gpu, color, 230, 20) != 0, "no quad");
  CHECK_SCENE(ReadPixel(gpu, color, 170, 20) != 0, "no fan");
  return {color};
}

Outputs SceneIndexed(Gpu& gpu) {
  BeginScene(gpu);
  std::vector<Vertex> vertices;
  for (uint32_t i = 0; i < 10; ++i) {
    float x = -1.0f + float(i / 2) * 0.5f;
    vertices.push_back({{x, (i & 1) ? -1.0f : 1.0f, 0.5f, 1.0f},
                        {float(i & 1), float(i) / 9.0f, 0.25f, 1.0f}});
  }
  uint32_t vertex_buffer = gpu.AllocateVertices(vertices);
  gpu.SetVertexFetch(0, vertex_buffer, uint32_t(vertices.size() * sizeof(Vertex)));
  // A strip with a restart, 16-bit, and a list, 32-bit.
  uint32_t indices_16 = gpu.Allocate(64, 256);
  const uint16_t strip[] = {0, 2, 1, 3, 0xFFFF, 4, 6, 5, 7, 0xFFFF};
  for (uint32_t i = 0; i < 10; i += 2) {
    gpu.Write32(indices_16 + i * 2, (uint32_t(strip[i]) << 16) | strip[i + 1]);
  }
  reg::PA_SU_SC_MODE_CNTL mode = {};
  mode.multi_prim_ib_ena = 1;
  gpu.SetRegister(mode);
  gpu.SetRegister(XE_GPU_REG_VGT_MULTI_PRIM_IB_RESET_INDX, UINT32_C(0xFFFF));
  gpu.DrawIndexed(PrimitiveType::kTriangleStrip, 9, indices_16, false, Endian::k8in16);
  mode.multi_prim_ib_ena = 0;
  gpu.SetRegister(mode);
  uint32_t indices_32 = gpu.Allocate(64, 256);
  const uint32_t list[] = {6, 8, 7};
  for (uint32_t i = 0; i < 3; ++i) {
    gpu.Write32(indices_32 + i * 4, list[i]);
  }
  gpu.DrawIndexed(PrimitiveType::kTriangleList, 3, indices_32, true, Endian::k8in32);
  Output color = ResolveColor(gpu);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, color, 30, 128) != 0, "first strip missing");
  CHECK_SCENE(ReadPixel(gpu, color, 96, 128) == 0, "strip not restarted");
  CHECK_SCENE(ReadPixel(gpu, color, 160, 128) != 0, "second strip missing");
  CHECK_SCENE(ReadPixel(gpu, color, 200, 20) != 0, "list missing");
  CHECK_SCENE(ReadPixel(gpu, color, 250, 250) == 0, "list too large");
  return {color};
}

Outputs SceneDepth(Gpu& gpu, DepthRenderTargetFormat format) {
  BeginScene(gpu, MsaaSamples::k1X, ColorRenderTargetFormat::k_8_8_8_8, format);
  gpu.SetDepthControl(true, true, xenos::CompareFunction::kLess);
  // Two planes intersecting.
  auto plane = [](float z_left, float z_right, const std::array<float, 4>& c) {
    std::vector<Vertex> vertices = SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, z_left, c);
    vertices[1].position[2] = z_right;
    return vertices;
  };
  DrawVertices(gpu, PrimitiveType::kRectangleList, plane(0.125f, 0.875f, kRed));
  DrawVertices(gpu, PrimitiveType::kRectangleList, plane(0.875f, 0.125f, kGreen));
  Output color = ResolveColor(gpu);
  Output depth = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, xenos::CopySampleSelect::k0, 4);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, color, 100, 50) == kRed8, "%08X", ReadPixel(gpu, color, 100, 50));
  CHECK_SCENE(ReadPixel(gpu, color, 150, 50) == kGreen8, "%08X", ReadPixel(gpu, color, 150, 50));
  if (format == DepthRenderTargetFormat::kD24S8) {
    // With resolution scaling, the first host pixel in a guest pixel is taken.
    double expected = 0.125 + 0.75 * (64.0 + 0.5 / g_scale) / 256.0;
    uint32_t value = ReadPixel(gpu, depth, 64, 64) >> 8;
    CHECK_SCENE(std::abs(double(value) - expected * 16777215.0) <= 16.0, "%06X", value);
  }
  return {color, depth};
}

Outputs SceneStencil(Gpu& gpu) {
  BeginScene(gpu, MsaaSamples::k1X, ColorRenderTargetFormat::k_8_8_8_8,
             DepthRenderTargetFormat::kD24S8, 0xFFFFFF05);
  reg::RB_DEPTHCONTROL control = {};
  control.stencil_enable = 1;
  control.stencilfunc = xenos::CompareFunction::kAlways;
  control.stencilzpass = xenos::StencilOp::kReplace;
  gpu.SetRegister(control);
  gpu.SetRegister(XE_GPU_REG_RB_STENCILREFMASK, UINT32_C(0x00FFFFA3));
  gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.5f, 0.5f, 0.5f, -0.5f, 0.5f, kRed));
  control.stencilfunc = xenos::CompareFunction::kEqual;
  control.stencilzpass = xenos::StencilOp::kInvert;
  gpu.SetRegister(control);
  gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0xF));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 0.0f, -1.0f, 0.5f, kGreen));
  Output color = ResolveColor(gpu);
  Output depth = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, xenos::CopySampleSelect::k0, 4);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, color, 100, 100) == kGreen8, "%08X", ReadPixel(gpu, color, 100, 100));
  CHECK_SCENE(ReadPixel(gpu, color, 150, 100) == 0, "%08X", ReadPixel(gpu, color, 150, 100));
  CHECK_SCENE(ReadPixel(gpu, color, 10, 100) == 0, "%08X", ReadPixel(gpu, color, 10, 100));
  CHECK_SCENE(ReadPixel(gpu, depth, 10, 100) == 0xFFFFFF05, "%08X", ReadPixel(gpu, depth, 10, 100));
  CHECK_SCENE(ReadPixel(gpu, depth, 150, 100) == 0xFFFFFFA3, "%08X",
              ReadPixel(gpu, depth, 150, 100));
  CHECK_SCENE(ReadPixel(gpu, depth, 100, 100) == 0xFFFFFF5C, "%08X",
              ReadPixel(gpu, depth, 100, 100));
  return {color, depth};
}

Outputs SceneBlendAlphaTest(Gpu& gpu) {
  BeginScene(gpu);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, {0.0f, 0.0f, 1.0f, 1.0f}));
  // Source alpha, inverse source alpha.
  gpu.SetRegister(kBlendControlRegisters[0],
                  UINT32_C(0x07060706));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 0.0f, -1.0f, 0.5f, {1.0f, 0.0f, 0.0f, 0.5f}));
  gpu.SetRegister(kBlendControlRegisters[0],
                  UINT32_C(0x00010001));
  reg::RB_COLORCONTROL color_control = {};
  color_control.alpha_test_enable = 1;
  color_control.alpha_func = xenos::CompareFunction::kGreater;
  gpu.SetRegister(color_control);
  gpu.SetRegister(XE_GPU_REG_RB_ALPHA_REF, 0.5f);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(0.0f, 1.0f, 1.0f, -1.0f, 0.5f, {0.0f, 1.0f, 0.0f, 0.0f},
                         {0.0f, 1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f}));
  Output color = ResolveColor(gpu);
  gpu.Submit();
  uint32_t blended = ReadPixel(gpu, color, 20, 20);
  CHECK_SCENE(std::abs(int32_t(blended & 0xFF) - 128) <= 1 &&
                  std::abs(int32_t((blended >> 16) & 0xFF) - 128) <= 1,
              "%08X", blended);
  CHECK_SCENE(ReadPixel(gpu, color, 140, 20) == kBlue8, "%08X", ReadPixel(gpu, color, 140, 20));
  CHECK_SCENE((ReadPixel(gpu, color, 220, 20) & 0xFFFFFF) == 0x00FF00, "%08X",
              ReadPixel(gpu, color, 220, 20));
  return {color};
}

Outputs SceneMultipleRenderTargets(Gpu& gpu) {
  BeginScene(gpu);
  gpu.SetColorTarget(1, 300, ColorRenderTargetFormat::k_16_16_16_16_FLOAT);
  gpu.SetColorTarget(2, 600, ColorRenderTargetFormat::k_2_10_10_10);
  gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0xFFF));
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader(3));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed, kGreen, kBlue));
  Output color_0 = ResolveColor(gpu);
  Output color_1 = ResolveColor(gpu, ColorFormat::k_16_16_16_16_FLOAT, 8,
                                xenos::CopySampleSelect::k0, 1);
  Output color_2 =
      ResolveColor(gpu, ColorFormat::k_2_10_10_10, 4, xenos::CopySampleSelect::k0, 2);
  gpu.Submit();
  CHECK_SCENE((ReadPixel(gpu, color_2, 0, 0) & 0x3FF) >= 1015, "%08X",
              ReadPixel(gpu, color_2, 0, 0));
  return {color_0, color_1, color_2};
}

// The same EDRAM memory drawn to in one format and read in another one.
Outputs SceneColorAliasing(Gpu& gpu, ColorRenderTargetFormat second_format,
                           ColorFormat second_resolve_format, uint32_t second_bytes) {
  BeginScene(gpu);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed, kGreen, kBlue));
  gpu.SetColorTarget(0, 0, second_format);
  // Only a part of the tiles is overwritten.
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.25f, 0.33f, 0.45f, -0.21f, 0.5f, {0.25f, 0.5f, 0.75f, 1.0f}));
  Output second = ResolveColor(gpu, second_resolve_format, second_bytes);
  gpu.SetColorTarget(0, 0, ColorRenderTargetFormat::k_8_8_8_8);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.9f, 0.9f, -0.7f, 0.7f, 0.5f, kBlue));
  Output first = ResolveColor(gpu);
  gpu.Submit();
  // Bits not overwritten must be preserved through the transfers.
  uint32_t corner = ReadPixel(gpu, first, 0, 0);
  CHECK_SCENE((corner & 0xFF) >= 0xFD && (corner >> 24) == 0xFF, "%08X", corner);
  CHECK_SCENE(ReadPixel(gpu, first, 20, 20) == kBlue8, "%08X", ReadPixel(gpu, first, 20, 20));
  return {second, first};
}

// Depth reinterpreted as color and the other way around.
Outputs SceneDepthAliasing(Gpu& gpu, DepthRenderTargetFormat depth_format) {
  BeginScene(gpu, MsaaSamples::k1X, ColorRenderTargetFormat::k_8_8_8_8, depth_format, 0x80000042);
  gpu.SetDepthControl(true, true, xenos::CompareFunction::kAlways);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.5f, 0.5f, 0.5f, -0.5f, 0.25f, kRed));
  // Load the depth as color. The two halves of every 80 samples are swapped in depth
  // buffers compared to color buffers.
  gpu.SetDepthControl(false, false, xenos::CompareFunction::kAlways);
  gpu.SetColorTarget(0, kDepthBase, ColorRenderTargetFormat::k_8_8_8_8);
  gpu.SetDepthTarget(0, depth_format);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, -0.8f, 0.8f, 0.25f,
                              {0x11 / 255.0f, 0x22 / 255.0f, 0x33 / 255.0f, 0x44 / 255.0f}));
  Output color = ResolveColor(gpu);
  // Use what was written as color as depth and stencil.
  gpu.SetColorTarget(0, 0, ColorRenderTargetFormat::k_8_8_8_8);
  gpu.SetDepthTarget(kDepthBase, depth_format);
  gpu.SetDepthControl(true, false, xenos::CompareFunction::kGreater);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.3f, kGreen));
  Output test = ResolveColor(gpu);
  Output depth = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, xenos::CopySampleSelect::k0, 4);
  gpu.Submit();
  CHECK_SCENE((ReadPixel(gpu, color, 20, 100) & 0xFF) == 0x42, "%08X",
              ReadPixel(gpu, color, 20, 100));
  CHECK_SCENE(ReadPixel(gpu, depth, 45, 5) == 0x44332211, "%08X", ReadPixel(gpu, depth, 45, 5));
  CHECK_SCENE(ReadPixel(gpu, depth, 20, 100) == 0x80000042, "%08X",
              ReadPixel(gpu, depth, 20, 100));
  if (depth_format == DepthRenderTargetFormat::kD24S8) {
    CHECK_SCENE((ReadPixel(gpu, color, 128, 128) >> 8) == 0x400000 ||
                    (ReadPixel(gpu, color, 128, 128) >> 8) == 0x3FFFFF,
                "%08X", ReadPixel(gpu, color, 128, 128));
    CHECK_SCENE(ReadPixel(gpu, test, 128, 128) == kGreen8, "%08X", ReadPixel(gpu, test, 128, 128));
    CHECK_SCENE(ReadPixel(gpu, test, 20, 100) == 0, "%08X", ReadPixel(gpu, test, 20, 100));
  }
  return {color, test, depth};
}

Outputs SceneMsaa(Gpu& gpu, MsaaSamples msaa) {
  BeginScene(gpu, msaa);
  // Not zero, so a missing draw can be told from a failed resolve.
  constexpr uint32_t kClear = 0x00400000;
  gpu.Clear(kSize, kSize, kClear, 0xFFFFFF00);
  Output cleared = ResolveColor(gpu);
  auto v = [](float x, float y, const std::array<float, 4>& c) {
    return Vertex{{x, y, 0.5f, 1.0f}, {c[0], c[1], c[2], c[3]}};
  };
  DrawVertices(gpu, PrimitiveType::kTriangleList,
               {v(-0.9f, 0.95f, kRed), v(0.9f, 0.3f, kRed), v(-0.3f, -0.9f, kRed)});
  xenos::CopySampleSelect average =
      msaa == MsaaSamples::k4X ? xenos::CopySampleSelect::k0123 : xenos::CopySampleSelect::k01;
  Output averaged = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, average);
  Output first = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, xenos::CopySampleSelect::k0);
  Output second = ResolveColor(gpu, ColorFormat::k_8_8_8_8, 4, xenos::CopySampleSelect::k1);
  // Load the samples as pixels of a 1x surface.
  gpu.SetSurface(msaa == MsaaSamples::k4X ? kSize * 2 : kSize, MsaaSamples::k1X);
  gpu.SetColorTarget(0, 0, ColorRenderTargetFormat::k_2_10_10_10);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.99f, 0.99f, -0.9f, 0.9f, 0.5f, kBlue));
  Output samples = ResolveColor(gpu, ColorFormat::k_2_10_10_10);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, cleared, 110, 110) == kClear, "%08X",
              ReadPixel(gpu, cleared, 110, 110));
  CHECK_SCENE(ReadPixel(gpu, averaged, 110, 110) == kRed8, "%08X, samples %08X %08X, as 1x %08X",
              ReadPixel(gpu, averaged, 110, 110), ReadPixel(gpu, first, 110, 110),
              ReadPixel(gpu, second, 110, 110), ReadPixel(gpu, samples, 220, 220));
  uint32_t partial = 0;
  for (uint32_t i = 0; i < kSize * kSize; ++i) {
    uint32_t red = ReadPixel(gpu, averaged, i % kSize, i / kSize) & 0xFF;
    partial += red > 0 && red < 255;
  }
  // One host pixel of every guest pixel is taken, so the smaller are host pixels, the
  // fewer of those taken contain an edge.
  CHECK_SCENE(partial > 50 / g_scale, "%u partially covered", partial);
  return {averaged, first, second, samples, cleared};
}

// A surface at the end of the EDRAM continuing from its beginning.
Outputs SceneWraparound(Gpu& gpu) {
  gpu.ResetState();
  // 256x256 at 32bpp 1x: 4 80x16-pixel tiles by 16 rows = 64 tiles.
  constexpr uint32_t kBase = 2048 - 30;
  gpu.SetSurface(kSize);
  gpu.SetViewport(float(kSize), float(kSize));
  gpu.SetScissor(0, 0, kSize, kSize);
  gpu.SetColorTarget(0, kBase, ColorRenderTargetFormat::k_8_8_8_8);
  gpu.SetDepthTarget(kDepthBase, DepthRenderTargetFormat::kD24S8);
  gpu.Clear(kSize, kSize, 0x01020304, 0);
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-0.75f, 0.75f, 0.75f, -0.75f, 0.5f, kRed, kGreen, kBlue));
  Output whole = ResolveColor(gpu);
  // The part after the wraparound accessed directly: tile row 10 is at tile
  // kBase + 40 - 2048 = 10, so a surface with the base 2 has it in the row 2.
  gpu.SetColorTarget(0, 2, ColorRenderTargetFormat::k_8_8_8_8);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, -0.9f, 0.9f, 0.5f, kBlue));
  Output wrapped = ResolveColor(gpu);
  gpu.SetColorTarget(0, kBase, ColorRenderTargetFormat::k_8_8_8_8);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(0.9f, 1.0f, 1.0f, 0.9f, 0.5f, kGreen));
  Output again = ResolveColor(gpu);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, whole, 5, 250) == 0x01020304, "%08X", ReadPixel(gpu, whole, 5, 250));
  for (uint32_t x = 0; x < kSize; x += 17) {
    CHECK_SCENE(ReadPixel(gpu, whole, x, 165) == ReadPixel(gpu, wrapped, x, 165 - 128), "%u", x);
  }
  // Drawn through the other surface. Row 0 there is row 8 here.
  CHECK_SCENE(ReadPixel(gpu, again, 3, 131) == kBlue8, "%08X", ReadPixel(gpu, again, 3, 131));
  CHECK_SCENE(ReadPixel(gpu, again, 253, 3) == kGreen8, "%08X", ReadPixel(gpu, again, 253, 3));
  return {whole, wrapped, again};
}

// The guest vertex shader is used as a domain shader.
Outputs SceneTessellation(Gpu& gpu, PrimitiveType type, xenos::TessellationMode mode,
                          float level) {
  BeginScene(gpu);
  reg::VGT_OUTPUT_PATH_CNTL output_path = {};
  output_path.path_select = xenos::VGTOutputPath::kTessellationEnable;
  gpu.SetRegister(output_path);
  reg::VGT_HOS_CNTL tessellation = {};
  tessellation.tess_mode = mode;
  gpu.SetRegister(tessellation);
  gpu.SetRegister(XE_GPU_REG_VGT_HOS_MIN_TESS_LEVEL, level - 1.0f);
  gpu.SetRegister(XE_GPU_REG_VGT_HOS_MAX_TESS_LEVEL, level - 1.0f);
  const float constants[4][4] = {{1.5f, 1.5f, 0.0f, 0.0f},
                                 {-0.75f, -0.75f, 0.5f, 1.0f},
                                 {1.0f, 1.0f, 0.0f, 0.0f},
                                 {0.0f, 0.0f, 0.0f, 1.0f}};
  for (uint32_t i = 0; i < 16; ++i) {
    gpu.SetRegister(XE_GPU_REG_SHADER_CONSTANT_000_X + i, constants[i >> 2][i & 3]);
  }
  // The domain location is r0.xyz for triangles, and r0.yz for quads.
  bool is_quad = type == PrimitiveType::kQuadPatch;
  auto location = is_quad ? R(0).Swizzled(1, 2, 0, 0) : R(0);
  XenosAssembler a;
  a.Alloc(ucode::AllocType::kVsPosition, 1);
  a.MadExport(XenosAssembler::Export::kVSPosition, location, C(0), C(1));
  a.Alloc(ucode::AllocType::kVsInterpolators, 1);
  a.MadExport(XenosAssembler::Export::kVSInterpolator0, location, C(2), C(3));
  gpu.SetShader(xenos::ShaderType::kVertex, a.Assemble());
  gpu.Draw(type, 1);
  Output color = ResolveColor(gpu);
  gpu.Submit();
  // Inside for both domains. Y is up in the clip space.
  constexpr uint32_t kX = 64, kY = 190;
  uint32_t actual = ReadPixel(gpu, color, kX, kY);
  float u = (((kX + 0.5f) / 128.0f - 1.0f) + 0.75f) / 1.5f;
  float v = ((1.0f - (kY + 0.5f) / 128.0f) + 0.75f) / 1.5f;
  CHECK_SCENE(std::abs(float(actual & 0xFF) - u * 255.0f) <= 2.0f &&
                  std::abs(float((actual >> 8) & 0xFF) - v * 255.0f) <= 2.0f,
              "%08X", actual);
  CHECK_SCENE((ReadPixel(gpu, color, 200, 60) != 0) == is_quad, "%08X",
              ReadPixel(gpu, color, 200, 60));
  CHECK_SCENE(!ReadPixel(gpu, color, 10, 10), "%08X", ReadPixel(gpu, color, 10, 10));
  return {color};
}

// The number of samples that passed the depth test, written to the guest memory.
Outputs SceneOcclusionQuery(Gpu& gpu) {
  BeginScene(gpu);
  uint32_t counts = gpu.Allocate(sizeof(xenos::xe_gpu_depth_sample_counts), 64);
  gpu.SetRegister(XE_GPU_REG_RB_SAMPLE_COUNT_ADDR, Gpu::Physical(counts));
  gpu.SetDepthControl(true, true, xenos::CompareFunction::kLessEqual);
  // Occluder in the left half.
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 0.0f, -1.0f, 0.25f, kRed));
  gpu.Packet3(xenos::PM4_EVENT_WRITE_ZPD, {21});
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.5f, 0.5f, 0.5f, -0.5f, 0.5f, kGreen));
  // The guest marks what's awaited, and the end of the query is recognized by that. Written
  // by the GPU as splitting the query between submissions is not supported by Direct3D 12.
  for (uint32_t i = 0; i < sizeof(xenos::xe_gpu_depth_sample_counts); i += 4) {
    gpu.Packet3(xenos::PM4_MEM_WRITE,
                {(Gpu::Physical(counts) + i) | uint32_t(Endian::k8in32), 0xFFFFFEED});
  }
  gpu.Packet3(xenos::PM4_EVENT_WRITE_ZPD, {21});
  gpu.Submit();
  auto& result = *gpu.memory().TranslateVirtual<xenos::xe_gpu_depth_sample_counts*>(counts);
  uint32_t passed = result.ZPass_A + result.ZPass_B;
  // 64x128 pixels. The depth function is less or equal.
  CHECK_SCENE(passed == 64 * 128, "%u passed", passed);
  return {{counts, sizeof(xenos::xe_gpu_depth_sample_counts)}};
}

// Resolve to a texture that's used as a source later.
Outputs SceneRenderToTexture(Gpu& gpu) {
  BeginScene(gpu);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed, kGreen, kBlue));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-0.5f, 0.5f, 0.5f, -0.5f, 0.5f, {1.0f, 1.0f, 1.0f, 1.0f}));
  Output texture = ResolveColor(gpu);
  gpu.Clear(kSize, kSize, 0, 0);
  gpu.SetTextureFetch(1, Gpu::MakeTextureFetch(texture.address, kSize, kSize,
                                               TextureFormat::k_8_8_8_8, true, Endian::k8in32));
  gpu.SetShader(xenos::ShaderType::kPixel, TexturePixelShader(1));
  // Flipped horizontally.
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, {1.0f, 0.0f, 0.0f, 0.0f},
                         {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 0.0f}));
  Output color = ResolveColor(gpu);
  gpu.Submit();
  for (uint32_t i = 0; i < kSize; i += 13) {
    uint32_t actual = ReadPixel(gpu, color, i, i), expected = ReadPixel(gpu, texture, 255 - i, i);
    for (uint32_t j = 0; j < 32; j += 8) {
      // Another host pixel is taken from the guest pixel with resolution scaling.
      CHECK_SCENE(std::abs(int32_t((actual >> j) & 0xFF) - int32_t((expected >> j) & 0xFF)) <=
                      (g_scale > 1 ? 2 : 0),
                  "%u: %08X, expected %08X", i, actual, expected);
    }
  }
  return {color};
}

Outputs SceneTextureFormat(Gpu& gpu, TextureFormat format, uint32_t block_bytes, uint32_t block_size,
                           Endian endian, bool linear_filter) {
  constexpr uint32_t kTextureSize = 64;
  uint32_t blocks = kTextureSize / block_size;
  uint32_t pitch_blocks = rex::align(blocks, UINT32_C(32));
  uint32_t size = pitch_blocks * pitch_blocks * block_bytes;
  uint32_t texture = gpu.Allocate(rex::align(size, UINT32_C(4096)));
  uint32_t random = 12345;
  for (uint32_t i = 0; i < size; i += 4) {
    random = random * 1664525 + 1013904223;
    uint32_t value = random ^ (random >> 13);
    if (format == TextureFormat::k_16_16_16_16_FLOAT) {
      // No infinities or not-a-number, whose filtering is host-dependent.
      value &= 0xBFFFBFFF;
    }
    gpu.Write32(texture + i, value);
  }
  BeginScene(gpu);
  gpu.SetTextureFetch(1, Gpu::MakeTextureFetch(texture, kTextureSize, kTextureSize, format, true,
                                               endian, linear_filter));
  gpu.SetShader(xenos::ShaderType::kPixel, TexturePixelShader(1));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, {0.0f, 0.0f, 0.0f, 0.0f},
                         {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}));
  Output color = ResolveColor(gpu);
  gpu.Submit();
  std::map<uint32_t, uint32_t> distinct;
  for (uint32_t i = 0; i < kSize * kSize; i += 7) {
    ++distinct[ReadPixel(gpu, color, i % kSize, i / kSize)];
  }
  CHECK_SCENE(distinct.size() > 16, "only %u distinct colors", uint32_t(distinct.size()));
  if (format == TextureFormat::k_8_8_8_8 && !linear_filter) {
    for (uint32_t i = 0; i < kTextureSize; ++i) {
      uint32_t texel = gpu.Read32(texture + GetTiledOffset(i, 63 - i, kTextureSize, 2));
      CHECK_SCENE(ReadPixel(gpu, color, i * 4 + 1, (63 - i) * 4 + 1) == texel, "%u: %08X %08X", i,
                  ReadPixel(gpu, color, i * 4 + 1, (63 - i) * 4 + 1), texel);
    }
  }
  return {color};
}

// A vertex buffer rewritten by the CPU at the same address between submissions.
Outputs SceneVertexCoherency(Gpu& gpu) {
  Outputs outputs;
  uint32_t vertices = gpu.Allocate(3 * sizeof(Vertex), 4096);
  const std::array<float, 4> colors[] = {kRed, kGreen, kBlue};
  for (uint32_t i = 0; i < 3; ++i) {
    std::vector<Vertex> data = SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, colors[i]);
    gpu.WriteFloats(vertices, data[0].position, 24);
    if (!i) {
      BeginScene(gpu);
      gpu.SetVertexFetch(0, vertices, 3 * sizeof(Vertex));
    }
    gpu.Draw(PrimitiveType::kRectangleList, 3);
    // Without writing the fetch constant again before the next draw.
    uint32_t size = kSize * kSize * 4;
    Output output = {gpu.Allocate(size), size};
    if (i == 2) {
      output = ResolveColor(gpu);
    }
    gpu.Submit();
    if (i == 2) {
      CHECK_SCENE(ReadPixel(gpu, output, 100, 100) == kBlue8, "%08X",
                  ReadPixel(gpu, output, 100, 100));
      outputs.push_back(output);
    }
  }
  return outputs;
}

xenos::xe_gpu_memexport_stream_t MakeExportStream(uint32_t address, uint32_t element_count,
                                                  ColorFormat format,
                                                  xenos::SurfaceNumberFormat number_format,
                                                  xenos::Endian128 endian) {
  xenos::xe_gpu_memexport_stream_t stream;
  std::memset(&stream, 0, sizeof(stream));
  stream.base_address = Gpu::Physical(address) >> 2;
  stream.const_0x1 = 1;
  stream.const_0x4b000000 = 0x4B000000;
  stream.endianness = endian;
  stream.format = format;
  stream.num_format = number_format;
  stream.const_0x4b0 = 0x4B0;
  stream.index_count = element_count;
  stream.const_0x96 = 0x96;
  return stream;
}
void SetStreamConstant(Gpu& gpu, uint32_t constant,
                       const xenos::xe_gpu_memexport_stream_t& stream) {
  const uint32_t* dwords = &stream.dword_0;
  for (uint32_t i = 0; i < 4; ++i) {
    gpu.SetRegister(XE_GPU_REG_SHADER_CONSTANT_000_X + constant * 4 + i, dwords[i]);
  }
}

// Writes attribute * 2 for each vertex.
Outputs SceneVertexMemExport(Gpu& gpu, bool indexed, bool rasterize) {
  constexpr uint32_t kCount = 150;
  std::vector<Vertex> vertices;
  for (uint32_t i = 0; i < kCount; ++i) {
    vertices.push_back({{-1.0f + float(i) / 75.0f, 0.0f, 0.5f, 1.0f},
                        {float(i), float(i) * 0.5f, -float(i), 1.0f}});
  }
  uint32_t vertex_buffer = gpu.AllocateVertices(vertices);
  uint32_t size = 4096;
  uint32_t destination = gpu.Allocate(size);
  // What isn't written must be preserved.
  for (uint32_t i = 0; i < size; i += 4) {
    gpu.Write32(destination + i, 0xCDCDCDCD);
  }
  BeginScene(gpu);
  XenosAssembler a;
  a.VertexFetch(1, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 0);
  a.VertexFetch(2, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 4);
  a.Alloc(ucode::AllocType::kMemory, 1);
  // eA = index * (0, 1, 0, 0) + stream.
  a.MadExport(XenosAssembler::Export::kExportAddress, R(0).Swizzled(0, 0, 0, 0), C(1), C(0));
  a.Alu(ucode::AluVectorOpcode::kAdd, uint32_t(XenosAssembler::Export::kExportData0), 0b1111, R(2),
        R(2), R(0), true);
  a.Alloc(ucode::AllocType::kVsPosition, 1);
  a.MovExport(XenosAssembler::Export::kVSPosition, R(1));
  a.Alloc(ucode::AllocType::kVsInterpolators, 1);
  a.MovExport(XenosAssembler::Export::kVSInterpolator0, C(2));
  gpu.SetShader(xenos::ShaderType::kVertex, a.Assemble());
  SetStreamConstant(gpu, 0,
                    MakeExportStream(destination, kCount, ColorFormat::k_32_32_32_32_FLOAT,
                                     xenos::SurfaceNumberFormat::kFloat,
                                     xenos::Endian128::k8in32));
  gpu.SetConstants(1, {0.0f, 1.0f, 0.0f, 0.0f});
  gpu.SetConstants(2, {0.0f, 1.0f, 0.0f, 1.0f});
  gpu.SetVertexFetch(0, vertex_buffer, kCount * sizeof(Vertex));
  if (!rasterize) {
    // Cull everything, only the vertex shader has an effect.
    reg::PA_CL_CLIP_CNTL clip = {};
    clip.dx_clip_space_def = 1;
    gpu.SetRegister(clip);
    reg::PA_SU_SC_MODE_CNTL mode = {};
    mode.cull_front = 1;
    mode.cull_back = 1;
    gpu.SetRegister(mode);
  }
  uint32_t draw_count = kCount;
  PrimitiveType type = rasterize ? PrimitiveType::kPointList : PrimitiveType::kTriangleList;
  if (rasterize) {
    gpu.SetRegister(XE_GPU_REG_PA_SU_POINT_SIZE, UINT32_C(0x00100010));
  }
  if (indexed) {
    // Only even elements, in the reverse order.
    draw_count = 75;
    uint32_t indices = gpu.Allocate(256, 256);
    for (uint32_t i = 0; i < 76; i += 2) {
      uint32_t first = 2 * (74 - std::min(i, UINT32_C(74)));
      uint32_t second = 2 * (74 - std::min(i + 1, UINT32_C(74)));
      gpu.Write32(indices + i * 2, (first << 16) | second);
    }
    gpu.DrawIndexed(type, draw_count, indices, false, Endian::k8in16);
  } else {
    gpu.Draw(type, draw_count);
  }
  Output color = ResolveColor(gpu);
  gpu.Submit();
  for (uint32_t i = 0; i < kCount; ++i) {
    bool written = !indexed || !(i & 1);
    float expected[] = {float(i) * 2.0f, float(i), float(i) * -2.0f, 2.0f};
    for (uint32_t j = 0; j < 4; ++j) {
      uint32_t bits = gpu.Read32(destination + i * 16 + j * 4);
      uint32_t expected_bits;
      std::memcpy(&expected_bits, &expected[j], 4);
      if (j == 2 && !i) {
        // Negative zero.
        bits &= 0x7FFFFFFF;
        expected_bits &= 0x7FFFFFFF;
      }
      if (!written) {
        expected_bits = 0xCDCDCDCD;
      }
      CHECK_SCENE(bits == expected_bits, "element %u.%u: %08X, expected %08X", i, j, bits,
                  expected_bits);
    }
  }
  CHECK_SCENE(gpu.Read32(destination + kCount * 16) == 0xCDCDCDCD, "%08X written after the end",
              gpu.Read32(destination + kCount * 16));
  if (rasterize) {
    CHECK_SCENE(ReadPixel(gpu, color, 128, 128) == kGreen8, "%08X",
                ReadPixel(gpu, color, 128, 128));
  }
  return {{destination, size}, color};
}

// One 8_8_8_8 element for each pixel.
Outputs ScenePixelMemExport(Gpu& gpu) {
  constexpr uint32_t kExportSize = 32;
  uint32_t size = 8192;
  uint32_t destination = gpu.Allocate(size);
  for (uint32_t i = 0; i < size; i += 4) {
    gpu.Write32(destination + i, 0xCDCDCDCD);
  }
  BeginScene(gpu);
  XenosAssembler a;
  // r0.x is x, r0.y is y in pixels, not normalized. index = floor(x) + floor(y) * 32.
  a.Alu(ucode::AluVectorOpcode::kFloor, 1, 0b1111, R(0), R(0), R(0));
  a.Alu(ucode::AluVectorOpcode::kMad, 2, 0b1111, R(1).Swizzled(1, 1, 1, 1),
        C(3).Swizzled(0, 0, 0, 0), R(1).Swizzled(0, 0, 0, 0));
  a.Alloc(ucode::AllocType::kMemory, 1);
  a.MadExport(XenosAssembler::Export::kExportAddress, R(2).Swizzled(0, 0, 0, 0), C(1), C(0));
  a.Alu(ucode::AluVectorOpcode::kMul, uint32_t(XenosAssembler::Export::kExportData0), 0b1111, R(1),
        C(2), R(0), true);
  a.Alloc(ucode::AllocType::kPsColors, 1);
  a.MovExport(XenosAssembler::Export::kPSColor0, C(4));
  gpu.SetShader(xenos::ShaderType::kPixel, a.Assemble());
  SetStreamConstant(gpu, 256,
                    MakeExportStream(destination, kExportSize * kExportSize,
                                     ColorFormat::k_8_8_8_8,
                                     xenos::SurfaceNumberFormat::kUnsignedInteger,
                                     xenos::Endian128::k8in32));
  gpu.SetConstants(257, {0.0f, 1.0f, 0.0f, 0.0f});
  gpu.SetConstants(258, {1.0f, 1.0f, 0.0f, 0.0f});
  gpu.SetConstants(259, {float(kExportSize), 0.0f, 0.0f, 0.0f});
  gpu.SetConstants(260, {0.0f, 1.0f, 0.0f, 1.0f});
  gpu.SetScissor(0, 0, kExportSize, kExportSize);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, {0.0f, 0.0f, 0.0f, 0.0f},
                         {float(kSize), 0.0f, 0.0f, 0.0f}, {0.0f, float(kSize), 0.0f, 0.0f}));
  gpu.SetScissor(0, 0, kSize, kSize);
  Output color = ResolveColor(gpu);
  gpu.Submit();
  for (uint32_t i = 0; i < kExportSize * kExportSize; ++i) {
    uint32_t value = gpu.Read32(destination + i * 4);
    uint32_t expected = (i % kExportSize) | ((i / kExportSize) << 8);
    if (value != expected) {
      CHECK_SCENE(false, "element %u: %08X, expected %08X", i, value, expected);
      break;
    }
  }
  CHECK_SCENE(gpu.Read32(destination + kExportSize * kExportSize * 4) == 0xCDCDCDCD,
              "written after the end");
  CHECK_SCENE(ReadPixel(gpu, color, 5, 5) == kGreen8, "%08X", ReadPixel(gpu, color, 5, 5));
  return {{destination, size}, color};
}

// The exported data used as vertices by the next draw without CPU involvement.
Outputs SceneMemExportToVertices(Gpu& gpu) {
  uint32_t destination = gpu.Allocate(4096);
  std::vector<Vertex> source = SolidRectangle(-0.5f, 0.5f, 0.5f, -0.5f, 0.5f, kRed);
  uint32_t vertex_buffer = gpu.AllocateVertices(source);
  BeginScene(gpu);
  XenosAssembler a;
  a.VertexFetch(1, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 0);
  a.VertexFetch(2, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 4);
  a.Alloc(ucode::AllocType::kMemory, 1);
  // Two elements for each vertex.
  a.MadExport(XenosAssembler::Export::kExportAddress, R(0).Swizzled(0, 0, 0, 0), C(1), C(0));
  a.MovExport(XenosAssembler::Export::kExportData0, R(1));
  a.MovExport(XenosAssembler::Export::kExportData1, R(2).Swizzled(1, 0, 2, 3));
  a.Alloc(ucode::AllocType::kVsPosition, 1);
  a.MovExport(XenosAssembler::Export::kVSPosition, R(1));
  gpu.SetShader(xenos::ShaderType::kVertex, a.Assemble());
  SetStreamConstant(gpu, 0,
                    MakeExportStream(destination, 6, ColorFormat::k_32_32_32_32_FLOAT,
                                     xenos::SurfaceNumberFormat::kFloat,
                                     xenos::Endian128::k8in32));
  gpu.SetConstants(1, {0.0f, 2.0f, 0.0f, 0.0f});
  gpu.SetVertexFetch(0, vertex_buffer, 3 * sizeof(Vertex));
  reg::PA_SU_SC_MODE_CNTL mode = {};
  mode.cull_front = 1;
  mode.cull_back = 1;
  gpu.SetRegister(mode);
  gpu.Draw(PrimitiveType::kTriangleList, 3);
  mode = {};
  gpu.SetRegister(mode);
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetVertexFetch(0, destination, 3 * sizeof(Vertex));
  gpu.Draw(PrimitiveType::kRectangleList, 3);
  Output color = ResolveColor(gpu);
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, color, 128, 128) == kGreen8, "%08X", ReadPixel(gpu, color, 128, 128));
  return {{destination, 4096}, color};
}

Outputs SceneSwap(Gpu& gpu) {
  BeginScene(gpu);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed, kGreen, kBlue));
  Output front_buffer = ResolveColor(gpu);
  // Identity gamma ramp.
  gpu.SetRegister(XE_GPU_REG_DC_LUT_RW_INDEX, UINT32_C(0));
  gpu.SetRegister(XE_GPU_REG_DC_LUT_WRITE_EN_MASK, UINT32_C(7));
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t value = (i * 1023 + 127) / 255;
    gpu.SetRegister(XE_GPU_REG_DC_LUT_30_COLOR, value | (value << 10) | (value << 20));
  }
  gpu.SetTextureFetch(0, Gpu::MakeTextureFetch(front_buffer.address, kSize, kSize,
                                               TextureFormat::k_8_8_8_8, true, Endian::k8in32));
  std::vector<uint32_t> swap = {xenos::kSwapSignature, Gpu::Physical(front_buffer.address), kSize,
                                kSize};
  gpu.Packet3(xenos::PM4_XE_SWAP, swap);
  gpu.Submit();
  ui::RawImage image;
  CHECK_SCENE(gpu.graphics().presenter()->CaptureGuestOutput(image), "no guest output");
  uint32_t scale = image.width / kSize;
  CHECK_SCENE(image.width == kSize * scale && image.height == kSize * scale && scale, "%ux%u",
              uint32_t(image.width), uint32_t(image.height));
  if (image.width && !image.data.empty()) {
    for (uint32_t i = 0; i < kSize; i += 15) {
      const uint8_t* pixel = image.data.data() + image.stride * (i * scale) + i * scale * 4;
      uint32_t expected = ReadPixel(gpu, front_buffer, i, i);
      for (uint32_t j = 0; j < 3; ++j) {
        CHECK_SCENE(std::abs(int32_t(pixel[j]) - int32_t((expected >> (8 * j)) & 0xFF)) <=
                        (scale > 1 ? 3 : 1),
                    "%u.%u: %u, expected %u", i, j, pixel[j], (expected >> (8 * j)) & 0xFF);
      }
    }
  }
  return {front_buffer};
}

// A grid with every cell in a separate draw, so that anything lost can be noticed.
Outputs SceneManyDraws(Gpu& gpu) {
  constexpr uint32_t kCells = 32;
  static_assert(kSize % kCells == 0);
  BeginScene(gpu);
  auto cell_color = [](uint32_t x, uint32_t y) {
    return std::array<float, 4>{(x * 8) / 255.0f, (y * 8) / 255.0f, 1.0f, 1.0f};
  };
  for (uint32_t i = 0; i < kCells * kCells; ++i) {
    uint32_t x = i % kCells, y = i / kCells;
    // Alternating a state too.
    gpu.SetDepthControl((i & 1) != 0, (i & 1) != 0, xenos::CompareFunction::kLessEqual);
    float left = float(x) * 2.0f / kCells - 1.0f, top = 1.0f - float(y) * 2.0f / kCells;
    DrawVertices(gpu, PrimitiveType::kRectangleList,
                 SolidRectangle(left, top, left + 2.0f / kCells, top - 2.0f / kCells, 0.5f,
                                cell_color(x, y)));
  }
  Output color = ResolveColor(gpu);
  gpu.Submit();
  uint32_t wrong = 0;
  for (uint32_t i = 0; i < kCells * kCells; ++i) {
    uint32_t x = i % kCells, y = i / kCells, cell = kSize / kCells;
    uint32_t expected = 0xFFFF0000 | (x * 8) | ((y * 8) << 8);
    wrong += ReadPixel(gpu, color, x * cell + cell / 2, y * cell + cell / 2) != expected;
  }
  CHECK_SCENE(!wrong, "%u of %u draws are missing or wrong", wrong, kCells * kCells);
  return {color};
}

// The same resolve again can be skipped, but only while the memory still has its result.
Outputs SceneRepeatedResolve(Gpu& gpu) {
  BeginScene(gpu);
  constexpr uint32_t kBytes = kSize * kSize * 4;
  const uint32_t address = gpu.Allocate(kBytes * 2);
  auto draw = [&](const std::array<float, 4>& color) {
    DrawVertices(gpu, PrimitiveType::kRectangleList,
                 SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, color));
  };
  auto resolve = [&](uint32_t offset) {
    gpu.Resolve(address + offset, kSize, kSize, kSize, kSize, ColorFormat::k_8_8_8_8, {});
    gpu.Submit();
  };
  auto count_wrong = [&](uint32_t offset, uint32_t size, uint32_t expected) {
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < size; i += 4) {
      wrong += gpu.Read32(address + offset + i) != expected;
    }
    return wrong;
  };
  draw({1.0f, 0.0f, 0.0f, 1.0f});
  resolve(0);
  resolve(0);
  CHECK_SCENE(!count_wrong(0, kBytes, kRed8), "%08X", gpu.Read32(address));
  // Changed by the CPU.
  for (uint32_t i = 0; i < kBytes; i += 1024) {
    gpu.Write32(address + i, 0x12345678);
  }
  resolve(0);
  CHECK_SCENE(!count_wrong(0, kBytes, kRed8), "%08X after writing", gpu.Read32(address));
  // Different contents.
  draw({0.0f, 1.0f, 0.0f, 1.0f});
  resolve(0);
  CHECK_SCENE(!count_wrong(0, kBytes, kGreen8), "%08X after drawing", gpu.Read32(address));
  // Partially overwritten by another resolve.
  draw({0.0f, 0.0f, 1.0f, 1.0f});
  resolve(kBytes / 2);
  CHECK_SCENE(!count_wrong(0, kBytes / 2, kGreen8) && !count_wrong(kBytes / 2, kBytes, kBlue8),
              "%08X %08X", gpu.Read32(address), gpu.Read32(address + kBytes / 2));
  resolve(0);
  CHECK_SCENE(!count_wrong(0, kBytes / 2 * 3, kBlue8), "%08X", gpu.Read32(address));
  return {{address, kBytes * 2}};
}

//
// EDRAM contents changing the owner. Compared between the optimizations and the backends.
//

// In the EDRAM the way it's used by Skate 2 and other games: color with multisampled depth after
// it, then the whole color memory for post-processing, and shadow maps.
struct EdramTarget {
  uint32_t base;
  uint32_t width, height;
  MsaaSamples msaa;
  bool is_depth;
  uint32_t format;
};
constexpr uint32_t kColor8888 = uint32_t(ColorRenderTargetFormat::k_8_8_8_8);
constexpr uint32_t kD24S8 = uint32_t(DepthRenderTargetFormat::kD24S8);

void SetEdramTarget(Gpu& gpu, const EdramTarget& target) {
  gpu.SetSurface(target.width, target.msaa);
  gpu.SetViewport(float(target.width), float(target.height));
  gpu.SetScissor(0, 0, target.width, target.height);
  if (target.is_depth) {
    gpu.SetDepthTarget(target.base, DepthRenderTargetFormat(target.format));
    gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0));
  } else {
    gpu.SetColorTarget(0, target.base, ColorRenderTargetFormat(target.format));
    gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0xF));
    gpu.SetRegister(XE_GPU_REG_RB_DEPTHCONTROL, UINT32_C(0));
  }
}
void ClearEdramTarget(Gpu& gpu, const EdramTarget& target, uint32_t value, uint32_t width = 0,
                      uint32_t height = 0) {
  Gpu::ResolveOptions options;
  options.clear_only = true;
  options.clear_color = !target.is_depth;
  options.clear_depth = target.is_depth;
  options.clear_color_value = options.clear_color_value_low = options.clear_depth_value = value;
  gpu.Resolve(0, 0, 0, width ? width : target.width, height ? height : target.height,
              ColorFormat::k_8_8_8_8, options);
}
Output ResolveEdramTarget(Gpu& gpu, const EdramTarget& target, uint32_t width, uint32_t height) {
  uint32_t size = rex::align(width, UINT32_C(32)) * rex::align(height, UINT32_C(32)) * 4;
  uint32_t address = gpu.Allocate(size);
  Gpu::ResolveOptions options;
  options.source = target.is_depth ? 4 : 0;
  // Formats other than 8_8_8_8 are resolved as they are.
  ColorFormat format = ColorFormat::k_8_8_8_8;
  if (!target.is_depth) {
    if (target.format == uint32_t(ColorRenderTargetFormat::k_2_10_10_10)) {
      format = ColorFormat::k_2_10_10_10;
    } else if (target.format == uint32_t(ColorRenderTargetFormat::k_32_FLOAT)) {
      format = ColorFormat::k_32_FLOAT;
    }
  }
  gpu.Resolve(address, rex::align(width, UINT32_C(32)), rex::align(height, UINT32_C(32)), width,
              height, format, options);
  return {address, size};
}
uint32_t ReadPixel(Gpu& gpu, const Output& output, uint32_t pitch, uint32_t x, uint32_t y) {
  return gpu.Read32(output.address + GetTiledOffset(x, y, pitch, 2));
}

// Warm the logical EDRAM buffer, then redraw only a small scissored region and
// clear a different part. Run with -direct to exercise the tile dump path.
Outputs SceneEdramResident(Gpu& gpu, MsaaSamples msaa) {
  const EdramTarget color = {0, 320, 128, msaa, false, kColor8888};
  gpu.ResetState();
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  SetEdramTarget(gpu, color);
  ClearEdramTarget(gpu, color, 0xFF000000);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kGreen));
  Outputs outputs = {ResolveEdramTarget(gpu, color, 320, 128),
                     ResolveEdramTarget(gpu, color, 320, 128)};
  gpu.SetScissor(80, 32, 120, 48);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed));
  gpu.SetScissor(0, 0, 320, 128);
  outputs.push_back(ResolveEdramTarget(gpu, color, 320, 128));
  ClearEdramTarget(gpu, color, 0xFF000000, 40, 16);
  outputs.push_back(ResolveEdramTarget(gpu, color, 320, 128));
  gpu.Submit();
  CHECK_SCENE(ReadPixel(gpu, outputs[0], 320, 100, 40) == kGreen8, "%08X",
              ReadPixel(gpu, outputs[0], 320, 100, 40));
  CHECK_SCENE(ReadPixel(gpu, outputs[1], 320, 100, 40) == kGreen8, "%08X",
              ReadPixel(gpu, outputs[1], 320, 100, 40));
  CHECK_SCENE(ReadPixel(gpu, outputs[2], 320, 100, 40) == kRed8, "%08X",
              ReadPixel(gpu, outputs[2], 320, 100, 40));
  CHECK_SCENE(ReadPixel(gpu, outputs[3], 320, 100, 40) == kRed8, "%08X",
              ReadPixel(gpu, outputs[3], 320, 100, 40));
  CHECK_SCENE(ReadPixel(gpu, outputs[3], 320, 200, 64) == kGreen8, "%08X",
              ReadPixel(gpu, outputs[3], 320, 200, 64));
  CHECK_SCENE(ReadPixel(gpu, outputs[3], 320, 8, 8) == 0xFF000000, "%08X",
              ReadPixel(gpu, outputs[3], 320, 8, 8));
  return outputs;
}

// With wrapping, one of the targets continues in the beginning of the EDRAM.
Outputs SceneEdramRandom(Gpu& gpu, uint32_t seed, bool is_wrapping = false) {
  const EdramTarget kTargets[] = {
      {0, 1280, 720, MsaaSamples::k1X, false, kColor8888},
      {0, 640, 512, MsaaSamples::k4X, false, kColor8888},
      {1024, 640, 512, MsaaSamples::k4X, true, kD24S8},
      {720, 1280, 720, MsaaSamples::k1X, true, kD24S8},
      {0, 1280, 512, MsaaSamples::k2X, false, kColor8888},
      {1024, 1280, 256, MsaaSamples::k2X, true, kD24S8},
      {0, 560, 1024, MsaaSamples::k1X, true, kD24S8},
      {0, 560, 1024, MsaaSamples::k1X, false, uint32_t(ColorRenderTargetFormat::k_2_10_10_10)},
      {1900, 640, is_wrapping ? 400u : 288u, MsaaSamples::k1X, false, kColor8888},
      {300, 1040, 640, MsaaSamples::k1X, true, uint32_t(DepthRenderTargetFormat::kD24FS8)},
      {1024, 640, 640, MsaaSamples::k1X, false, uint32_t(ColorRenderTargetFormat::k_32_FLOAT)},
  };
  // Everything here may get reinterpreted as 24-bit depth. Some software devices store it with
  // the precision of 32-bit floating-point numbers, and each copy may change odd values above
  // 0x400000 by one (see SceneEdramDepthPrecision), so avoiding copies makes a difference.
  // Using only smaller values, so the results have to be identical.
  uint64_t state = (seed + uint32_t(REXCVAR_GET(test_random_seed))) * UINT64_C(0x9E3779B97F4A7C15) + 1;
  auto random = [&state](uint32_t count) {
    state = state * UINT64_C(6364136223846793005) + 1442695040888963407;
    return uint32_t(state >> 33) % count;
  };
  gpu.ResetState();
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  // Everything has to have defined contents.
  EdramTarget whole = {0, 1280, 2048, MsaaSamples::k1X, false, kColor8888};
  SetEdramTarget(gpu, whole);
  ClearEdramTarget(gpu, whole, 0x30302010);
  Outputs outputs;
  for (int32_t i = 0; i < REXCVAR_GET(test_random_steps); ++i) {
    const EdramTarget& target = kTargets[random(uint32_t(std::size(kTargets)))];
    SetEdramTarget(gpu, target);
    // Not in the middle of 8x8 blocks, to have less to compare.
    float left = -1.0f, top = 1.0f, right = 1.0f, bottom = -1.0f;
    if (random(2)) {
      left += float(random(16)) / 16.0f;
      top -= float(random(16)) / 16.0f;
      right -= float(random(12)) / 16.0f;
      bottom += float(random(12)) / 16.0f;
    }
    if (!random(4)) {
      // Never on the edges of tiles: with multisampling, some software rasterizers (seen in
      // LLVMpipe) also draw to a sample of the pixels right outside.
      auto edge = [&](uint32_t range) { return (random(range) & ~UINT32_C(7)) + 4; };
      gpu.SetScissor(edge(target.width / 2), edge(target.height / 2),
                     target.width - edge(target.width / 4),
                     target.height - edge(target.height / 4));
    }
    uint32_t operation = random(8);
    if (REXCVAR_GET(test_random_steps) != 60) {
      std::printf("  %d: %s, base %u, %ux%u, %ux, %s format %u\n", i + 1,
                  operation == 0   ? "clear"
                  : operation == 1 ? "resolve"
                                   : "draw",
                  target.base, target.width, target.height, 1 << uint32_t(target.msaa),
                  target.is_depth ? "depth" : "color", target.format);
    }
    const float alpha_scale =
        target.format == uint32_t(ColorRenderTargetFormat::k_2_10_10_10) ? 0.0f : 1.0f;
    if (operation == 0) {
      uint32_t value = random(2) ? random(4) * 0x01010101 : (random(0x4000) << 16) | random(0x100);
      bool is_partial = !random(3);
      ClearEdramTarget(gpu, target, value, is_partial ? target.width / 2 + 24 : 0,
                       is_partial ? target.height / 2 + 8 : 0);
    } else if (operation == 1) {
      outputs.push_back(ResolveEdramTarget(gpu, target, std::min(target.width, UINT32_C(640)),
                                           std::min(target.height, UINT32_C(512))));
    } else {
      std::array<float, 4> color = {float(random(256)) / 255.0f, float(random(256)) / 255.0f,
                                    float(random(256)) / 255.0f, float(random(64)) / 255.0f * alpha_scale};
      float depth = target.format == kD24S8 ? xenos::UNorm24To32(random(64) * UINT32_C(0x10101))
                                            : float(random(256)) / 1048576.0f;
      if (target.is_depth) {
        reg::RB_DEPTHCONTROL control = {};
        control.z_enable = random(4) != 0;
        control.z_write_enable = random(4) != 0;
        static const xenos::CompareFunction kFunctions[] = {
            xenos::CompareFunction::kAlways, xenos::CompareFunction::kLess,
            xenos::CompareFunction::kGreaterEqual};
        control.zfunc = kFunctions[random(3)];
        control.stencil_enable = random(2);
        control.stencilfunc =
            random(2) ? xenos::CompareFunction::kAlways : xenos::CompareFunction::kNotEqual;
        control.stencilzpass = xenos::StencilOp(random(8));
        control.stencilzfail = random(2) ? xenos::StencilOp(random(8)) : control.stencilzpass;
        control.stencilfail = random(2) ? xenos::StencilOp::kKeep : xenos::StencilOp(random(8));
        gpu.SetRegister(control);
        uint32_t write_mask = random(2) ? 0xFF : 1 << random(8);
        gpu.SetRegister(XE_GPU_REG_RB_STENCILREFMASK,
                        (write_mask << 16) | 0xFF00 | (random(2) ? random(4) : random(256)));
      } else {
        gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, random(3) ? UINT32_C(0xF) : 1 + random(15));
        // The contents may be NaN in the float formats, not blending them.
        bool is_blended = target.format == kColor8888 && !random(3);
        gpu.SetRegister(kBlendControlRegisters[0],
                        is_blended ? UINT32_C(0x07060706) : UINT32_C(0x00010001));
        reg::RB_COLORCONTROL color_control = {};
        color_control.alpha_test_enable = !random(4);
        color_control.alpha_func = xenos::CompareFunction::kGreater;
        gpu.SetRegister(color_control);
        gpu.SetRegister(XE_GPU_REG_RB_ALPHA_REF, 0.125f);
      }
      if (random(2)) {
        DrawVertices(gpu, PrimitiveType::kRectangleList,
                     SolidRectangle(left, top, right, bottom, depth, color));
      } else {
        auto vertex = [&](float x, float y) {
          return Vertex{{x, y, depth, 1.0f}, {color[0], color[1], color[2], color[3]}};
        };
        // Sometimes only a triangle, which doesn't cover everything.
        std::vector<Vertex> vertices = {vertex(left, top), vertex(right, top),
                                        vertex(left, bottom)};
        if (random(3)) {
          vertices.push_back(vertex(right, bottom));
        }
        DrawVertices(gpu, PrimitiveType::kTriangleStrip, vertices);
      }
    }
  }
  // Everything in the end.
  SetEdramTarget(gpu, whole);
  outputs.push_back(ResolveEdramTarget(gpu, whole, 1280, 2048));
  gpu.Submit();
  return outputs;
}

// Depth values going from color to depth and back, without anything drawn over them. Exact on
// devices with real 24-bit depth buffers.
Outputs SceneEdramDepthPrecision(Gpu& gpu) {
  const EdramTarget color = {0, 1280, 512, MsaaSamples::k1X, false, kColor8888};
  const EdramTarget depth = {0, 1280, 512, MsaaSamples::k1X, true, kD24S8};
  gpu.ResetState();
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  // 8x8 blocks with different values.
  constexpr uint32_t kColumns = 160, kRows = 64;
  uint32_t texture = gpu.Allocate(kColumns * 8 * kRows * 8 * 4);
  auto get_value = [](uint32_t x, uint32_t y) {
    uint32_t index = (y >> 3) * kColumns + (x >> 3);
    // Both odd and even, the rounding depends on that.
    return ((index * 1637 + ((index >> 1) & 7)) << 8) | (index & 0xFF);
  };
  for (uint32_t y = 0; y < kRows * 8; ++y) {
    for (uint32_t x = 0; x < kColumns * 8; ++x) {
      gpu.Write32(texture + (y * kColumns * 8 + x) * 4, get_value(x, y));
    }
  }
  SetEdramTarget(gpu, color);
  gpu.SetTextureFetch(1, Gpu::MakeTextureFetch(texture, kColumns * 8, kRows * 8,
                                               TextureFormat::k_8_8_8_8, false, Endian::k8in32));
  gpu.SetShader(xenos::ShaderType::kPixel, TexturePixelShader(1));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               Rectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, {0.0f, 0.0f, 0.0f, 0.0f},
                         {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}));
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  Outputs outputs = {ResolveEdramTarget(gpu, color, 1280, 512)};
  for (uint32_t i = 0; i < 2; ++i) {
    SetEdramTarget(gpu, depth);
    // Needs the contents, but changes nothing.
    gpu.SetDepthControl(true, false, xenos::CompareFunction::kNever);
    DrawVertices(gpu, PrimitiveType::kRectangleList,
                 SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed));
    outputs.push_back(ResolveEdramTarget(gpu, depth, 1280, 512));
    SetEdramTarget(gpu, color);
    gpu.SetRegister(kBlendControlRegisters[0], UINT32_C(0x01000100));
    DrawVertices(gpu, PrimitiveType::kRectangleList,
                 SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed));
    gpu.SetRegister(kBlendControlRegisters[0], UINT32_C(0x00010001));
  }
  gpu.Submit();
  uint32_t changed_count = 0, first_changed = 0, largest_change = 0;
  for (uint32_t y = 0; y < kRows * 8; y += 8) {
    for (uint32_t x = 0; x < kColumns * 8; x += 8) {
      uint32_t before = ReadPixel(gpu, outputs[0], 1280, x, y) >> 8;
      // The halves of 80-sample tiles are swapped in depth buffers.
      uint32_t depth_x = x % 80 < 40 ? x + 40 : x - 40;
      uint32_t after = ReadPixel(gpu, outputs[1], 1280, depth_x, y) >> 8;
      if (before != after) {
        first_changed = changed_count++ ? std::min(first_changed, before) : before;
        largest_change = std::max(largest_change, uint32_t(std::abs(int32_t(after - before))));
      }
    }
  }
  std::printf("  %u of %u depth values changed by the device, from %06X, by at most %u\n",
              changed_count, kColumns * kRows, first_changed, largest_change);
  CHECK_SCENE(largest_change <= 1, "%u", largest_change);
  return outputs;
}

// Screen-space draw without clipping, like those of the Direct3D 9 runtime and
// post-processing, with the vertices in pixels.
void DrawUnclipped(Gpu& gpu, uint32_t width, uint32_t height, const std::array<float, 4>& color) {
  reg::PA_CL_VTE_CNTL vte = {};
  vte.vtx_xy_fmt = vte.vtx_z_fmt = vte.vtx_w0_fmt = 1;
  gpu.SetRegister(vte);
  reg::PA_CL_CLIP_CNTL clip = {};
  clip.clip_disable = 1;
  clip.dx_clip_space_def = 1;
  gpu.SetRegister(clip);
  gpu.SetRegister(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR, (UINT32_C(8192) << 16) | 8192);
  gpu.SetRegister(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR, (UINT32_C(8192) << 16) | 8192);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(0.0f, 0.0f, float(width), float(height), 0.0f, color));
  vte.vport_x_scale_ena = vte.vport_x_offset_ena = vte.vport_y_scale_ena =
      vte.vport_y_offset_ena = vte.vport_z_scale_ena = vte.vport_z_offset_ena = 1;
  vte.vtx_xy_fmt = vte.vtx_z_fmt = 0;
  gpu.SetRegister(vte);
  clip.clip_disable = 0;
  gpu.SetRegister(clip);
}

// A frame with the depth being used again after each of many post-processing passes, none of
// which touch it, but which may do in the opinion of the emulation.
Outputs SceneEdramFrame(Gpu& gpu) {
  const EdramTarget color = {0, 640, 512, MsaaSamples::k4X, false, kColor8888};
  const EdramTarget depth = {1024, 640, 512, MsaaSamples::k4X, true, kD24S8};
  const EdramTarget pass = {0, 1280, 720, MsaaSamples::k1X, false, kColor8888};
  gpu.ResetState();
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  SetEdramTarget(gpu, color);
  ClearEdramTarget(gpu, color, 0x80000000);
  SetEdramTarget(gpu, depth);
  ClearEdramTarget(gpu, depth, 0xFFFFFF00);
  // Depth and one bit of the stencil in the left half.
  reg::RB_DEPTHCONTROL control = {};
  control.z_enable = control.z_write_enable = control.stencil_enable = 1;
  control.zfunc = xenos::CompareFunction::kLess;
  control.stencilfunc = xenos::CompareFunction::kAlways;
  control.stencilzpass = xenos::StencilOp::kReplace;
  gpu.SetRegister(control);
  gpu.SetRegister(XE_GPU_REG_RB_STENCILREFMASK, UINT32_C(0x00FFFF10));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 0.0f, -1.0f, 0.5f, kRed));
  Outputs outputs;
  for (uint32_t i = 0; i < 6; ++i) {
    SetEdramTarget(gpu, pass);
    DrawUnclipped(gpu, 320, 180 + 16 * i, {float(i) / 8.0f, 0.5f, 0.25f, 1.0f});
    if (i == 2) {
      // Covering a part of what was drawn, with the previous contents visible.
      gpu.SetRegister(kBlendControlRegisters[0], UINT32_C(0x07060706));
      DrawUnclipped(gpu, 160, 100, {1.0f, 1.0f, 1.0f, 0.5f});
      gpu.SetRegister(kBlendControlRegisters[0], UINT32_C(0x00010001));
    }
    outputs.push_back(ResolveEdramTarget(gpu, pass, 320, 256));
    // Draw where the stencil is set, without changing the depth.
    SetEdramTarget(gpu, color);
    gpu.SetDepthTarget(depth.base, DepthRenderTargetFormat::kD24S8);
    control.z_write_enable = 0;
    control.stencilfunc = xenos::CompareFunction::kEqual;
    control.stencilzpass = xenos::StencilOp::kKeep;
    gpu.SetRegister(control);
    DrawVertices(gpu, PrimitiveType::kRectangleList,
                 SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.25f, i & 1 ? kGreen : kBlue));
  }
  SetEdramTarget(gpu, depth);
  outputs.push_back(ResolveEdramTarget(gpu, depth, 640, 512));
  SetEdramTarget(gpu, color);
  outputs.push_back(ResolveEdramTarget(gpu, color, 640, 512));
  gpu.Submit();
  const Output& final_depth = outputs[outputs.size() - 2];
  const Output& final_color = outputs.back();
  CHECK_SCENE(ReadPixel(gpu, final_depth, 640, 100, 500) == 0x7FFFFF10 ||
                  ReadPixel(gpu, final_depth, 640, 100, 500) == 0x80000010,
              "%08X", ReadPixel(gpu, final_depth, 640, 100, 500));
  CHECK_SCENE(ReadPixel(gpu, final_depth, 640, 500, 500) == 0xFFFFFF00, "%08X",
              ReadPixel(gpu, final_depth, 640, 500, 500));
  CHECK_SCENE(ReadPixel(gpu, final_color, 640, 100, 500) == kGreen8, "%08X",
              ReadPixel(gpu, final_color, 640, 100, 500));
  CHECK_SCENE(ReadPixel(gpu, outputs[0], 320, 300, 170) == 0xFF408000 ||
                  (ReadPixel(gpu, outputs[0], 320, 300, 170) >> 24) == 0xFF,
              "%08X", ReadPixel(gpu, outputs[0], 320, 300, 170));
  return outputs;
}

// Values known because of clears going through other formats, and stencil bits changed one by
// one, in both aspects independently.
Outputs SceneEdramAspects(Gpu& gpu, MsaaSamples msaa) {
  const EdramTarget depth = {1024, 640, 256, msaa, true, kD24S8};
  const EdramTarget color = {1024, 640, 256, msaa, false, kColor8888};
  gpu.ResetState();
  gpu.SetShader(xenos::ShaderType::kVertex, PassthroughVertexShader());
  gpu.SetShader(xenos::ShaderType::kPixel, InterpolatorPixelShader());
  // Cleared as color, used as depth.
  SetEdramTarget(gpu, color);
  ClearEdramTarget(gpu, color, 0x80000042);
  SetEdramTarget(gpu, depth);
  reg::RB_DEPTHCONTROL control = {};
  control.stencil_enable = 1;
  control.stencilfunc = xenos::CompareFunction::kAlways;
  control.stencilzpass = xenos::StencilOp::kInvert;
  gpu.SetRegister(control);
  gpu.SetRegister(XE_GPU_REG_RB_STENCILREFMASK, UINT32_C(0x0008FF00));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 0.0f, -1.0f, 0.5f, kRed));
  // To color, only the red channel, which is the stencil, of a part of it is overwritten.
  SetEdramTarget(gpu, color);
  gpu.SetRegister(XE_GPU_REG_RB_COLOR_MASK, UINT32_C(0b0001));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, 0.0f, 0.5f, {0x21 / 255.0f, 1.0f, 1.0f, 1.0f}));
  // Back to depth, and only the depth is replaced.
  SetEdramTarget(gpu, depth);
  gpu.SetDepthControl(true, true, xenos::CompareFunction::kAlways);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.25f, kRed));
  Output first = ResolveEdramTarget(gpu, depth, 640, 256);
  // Now only the stencil is replaced, with the depth going through color.
  SetEdramTarget(gpu, color);
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, -0.75f, 0.5f, 0.5f, kBlue));
  SetEdramTarget(gpu, depth);
  control.stencilzpass = xenos::StencilOp::kReplace;
  gpu.SetRegister(control);
  gpu.SetRegister(XE_GPU_REG_RB_STENCILREFMASK, UINT32_C(0x00FFFF77));
  DrawVertices(gpu, PrimitiveType::kRectangleList,
               SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.5f, kRed));
  Output second = ResolveEdramTarget(gpu, depth, 640, 256);
  gpu.Submit();
  CHECK_SCENE((ReadPixel(gpu, first, 640, 10, 10) & 0xFF) == 0x21, "%08X",
              ReadPixel(gpu, first, 640, 10, 10));
  CHECK_SCENE((ReadPixel(gpu, first, 640, 10, 250) & 0xFF) == 0x4A, "%08X",
              ReadPixel(gpu, first, 640, 10, 250));
  CHECK_SCENE((ReadPixel(gpu, first, 640, 630, 250) & 0xFF) == 0x42, "%08X",
              ReadPixel(gpu, first, 640, 630, 250));
  for (uint32_t x : {10, 600}) {
    uint32_t value = ReadPixel(gpu, second, 640, x, 250);
    CHECK_SCENE((value & 0xFF) == 0x77 && ((value >> 8) == 0x400000 || (value >> 8) == 0x3FFFFF),
                "%08X", value);
  }
  return {first, second};
}


#if REX_PLATFORM_WIN32
// Measures the CPU time of the GPU commands thread, and optionally samples its
// instruction pointer, printing the module and the offset, to be resolved with symbols.
class ThreadSampler {
 public:
  ~ThreadSampler() {
    if (thread_) {
      CloseHandle(thread_);
    }
  }
  bool Find() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry = {};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more && !thread_;
         more = Thread32Next(snapshot, &entry)) {
      if (entry.th32OwnerProcessID != GetCurrentProcessId()) {
        continue;
      }
      HANDLE thread =
          OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                     entry.th32ThreadID);
      PWSTR description = nullptr;
      if (thread && SUCCEEDED(GetThreadDescription(thread, &description)) && description) {
        if (std::wstring_view(description).starts_with(L"GPU Commands")) {
          std::swap(thread, thread_);
        }
        LocalFree(description);
      }
      if (thread) {
        CloseHandle(thread);
      }
    }
    CloseHandle(snapshot);
    return thread_ != nullptr;
  }
  double GetCpuMilliseconds() const { return thread_ ? GetCpuTime(thread_) / 10000.0 : 0.0; }
  void Start() {
    running_ = true;
    sampler_ = std::thread([this]() {
      while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CONTEXT context = {};
        context.ContextFlags = CONTEXT_CONTROL;
        if (SuspendThread(thread_) == DWORD(-1)) {
          break;
        }
        if (GetThreadContext(thread_, &context)) {
          addresses_.push_back(uintptr_t(context.Rip));
        }
        ResumeThread(thread_);
      }
    });
  }
  void Stop() {
    if (!sampler_.joinable()) {
      return;
    }
    running_ = false;
    sampler_.join();
    for (uintptr_t address : addresses_) {
      HMODULE module = nullptr;
      char path[MAX_PATH] = "?";
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<const char*>(address), &module)) {
        GetModuleFileNameA(module, path, MAX_PATH);
      }
      const char* name = std::strrchr(path, '\\');
      std::printf("SAMPLE %s %llX\n", name ? name + 1 : path,
                  static_cast<unsigned long long>(address - uintptr_t(module)));
    }
  }

 private:
  static uint64_t GetCpuTime(HANDLE thread) {
    FILETIME creation, exit, kernel, user;
    if (!GetThreadTimes(thread, &creation, &exit, &kernel, &user)) {
      return 0;
    }
    return ((uint64_t(user.dwHighDateTime) + kernel.dwHighDateTime) << 32) +
           user.dwLowDateTime + kernel.dwLowDateTime;
  }

  HANDLE thread_ = nullptr;
  std::atomic<bool> running_{false};
  std::thread sampler_;
  std::vector<uintptr_t> addresses_;
};
#endif

// How long the backend and the driver take on the CPU to submit a frame with as many
// draws as the game has in a level. Little is drawn, so it's not about the GPU. The time
// is until the guest's fence after the draws, which doesn't wait for the host GPU.
int DrawBenchmark(Gpu& gpu, uint32_t frame_count) {
  constexpr uint32_t kDraws = 5000, kBuffers = 64, kTextures = 16;
  std::vector<uint32_t> buffers, textures;
  for (uint32_t i = 0; i < kBuffers; ++i) {
    float x = float(i % 8) / 4.0f - 1.0f, y = 1.0f - float(i / 8) / 4.0f;
    buffers.push_back(gpu.AllocateVertices(
        SolidRectangle(x, y, x + 0.0625f, y - 0.0625f, 0.5f, {0.5f, 0.5f, 0.5f, 1.0f})));
  }
  for (uint32_t i = 0; i < kTextures; ++i) {
    textures.push_back(gpu.Allocate(64 * 64 * 4));
    gpu.Write32(textures.back(), i);
  }
  // Uses many float constants, like the shaders of the game.
  XenosAssembler vertex_shader;
  vertex_shader.VertexFetch(1, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 0);
  vertex_shader.VertexFetch(2, 0, 0, VertexFormat::k_32_32_32_32_FLOAT, 8, 4);
  vertex_shader.Alloc(ucode::AllocType::kVsPosition, 1);
  vertex_shader.MovExport(XenosAssembler::Export::kVSPosition, R(1));
  vertex_shader.Alloc(ucode::AllocType::kVsInterpolators, 1);
  vertex_shader.MovExport(XenosAssembler::Export::kVSInterpolator0, R(2));
  BeginScene(gpu);
  gpu.SetShader(xenos::ShaderType::kVertex, vertex_shader.Assemble());
  gpu.SetShader(xenos::ShaderType::kPixel, TexturePixelShader(1));
  for (uint32_t i = 0; i < kDraws; ++i) {
    if (!(i % 4)) {
      gpu.SetTextureFetch(1, Gpu::MakeTextureFetch(textures[i / 4 % kTextures], 64, 64,
                                                   TextureFormat::k_8_8_8_8, true,
                                                   Endian::k8in32));
    }
    if (!(i % 8)) {
      gpu.SetDepthControl((i & 8) != 0, (i & 8) != 0, xenos::CompareFunction::kLessEqual);
    }
    // The transformation of the object.
    std::vector<uint32_t> constants(16 * 4);
    for (uint32_t j = 0; j < constants.size(); ++j) {
      constants[j] = i + j;
    }
    gpu.SetConstantRange(0, 0, constants);
    // Changed for some of the draws only.
    gpu.SetVertexFetch(0, buffers[i / 2 % kBuffers], 3 * sizeof(Vertex));
    gpu.Draw(PrimitiveType::kRectangleList, 3);
  }
  std::vector<uint32_t> commands = gpu.TakeCommands();
  std::vector<double> times;
#if REX_PLATFORM_WIN32
  ThreadSampler sampler;
  double cpu_start = 0.0;
  if (!sampler.Find()) {
    std::printf("The GPU commands thread is not found\n");
    return 1;
  }
#endif
  constexpr uint32_t kWarmUp = 5;
  for (uint32_t i = 0; i < kWarmUp + frame_count; ++i) {
#if REX_PLATFORM_WIN32
    if (i == kWarmUp) {
      if (REXCVAR_GET(test_draw_benchmark_profile)) {
        sampler.Start();
      }
      cpu_start = sampler.GetCpuMilliseconds();
    }
#endif
    gpu.SetCommands(commands);
    double milliseconds = gpu.Submit();
    if (i >= kWarmUp) {
      times.push_back(milliseconds);
    }
  }
#if REX_PLATFORM_WIN32
  double cpu_time = (sampler.GetCpuMilliseconds() - cpu_start) / frame_count;
  std::printf("GPU commands thread: %.2f ms of CPU time per frame (%.2f us per draw)\n", cpu_time,
              cpu_time * 1000.0 / kDraws);
  sampler.Stop();
#endif
  std::sort(times.begin(), times.end());
  std::printf("%u draws: median %.2f ms, fastest %.2f ms (%.2f us per draw)\n", kDraws,
              times[times.size() / 2], times.front(), times[times.size() / 2] * 1000.0 / kDraws);
  return 0;
}

// The same EDRAM range used as depth with stencil and as color in turns, with one stencil
// bit used.
int TransferBenchmark(Gpu& gpu, uint32_t frame_count) {
  constexpr uint32_t kTransferPairs = 16;
  for (uint32_t i = 0; i < frame_count; ++i) {
    BeginScene(gpu, MsaaSamples::k4X, ColorRenderTargetFormat::k_8_8_8_8,
               DepthRenderTargetFormat::kD24S8, 0x80000001);
    for (uint32_t j = 0; j < kTransferPairs; ++j) {
      gpu.SetColorTarget(0, kDepthBase, ColorRenderTargetFormat::k_8_8_8_8);
      gpu.SetDepthTarget(0, DepthRenderTargetFormat::kD24S8);
      gpu.SetDepthControl(false, false, xenos::CompareFunction::kAlways);
      DrawVertices(gpu, PrimitiveType::kRectangleList,
                   SolidRectangle(-1.0f, 1.0f, -0.8f, 0.8f, 0.25f,
                                  {1 / 255.0f, 0x22 / 255.0f, 0x33 / 255.0f, 0x44 / 255.0f}));
      gpu.SetColorTarget(0, 0, ColorRenderTargetFormat::k_8_8_8_8);
      gpu.SetDepthTarget(kDepthBase, DepthRenderTargetFormat::kD24S8);
      gpu.SetDepthControl(true, false, xenos::CompareFunction::kGreater);
      DrawVertices(gpu, PrimitiveType::kRectangleList,
                   SolidRectangle(-1.0f, 1.0f, 1.0f, -1.0f, 0.3f, kGreen));
    }
    gpu.Submit();
    SceneSwap(gpu);
  }
  return g_failure_count ? 1 : 0;
}

// For comparing the optimizations on a GPU without the game.
int FrameBenchmark(Gpu& gpu, uint32_t frame_count) {
  g_scene = "frame_benchmark";
  for (uint32_t i = 0; i < frame_count; ++i) {
    SceneEdramFrame(gpu);
    SceneSwap(gpu);
    gpu.FreeSceneAllocations();
  }
  std::printf("%d differences\n", g_failure_count);
  return g_failure_count ? 1 : 0;
}

struct Scene {
  const char* name;
  std::function<Outputs(Gpu&)> function;
  // For comparing the backends: the largest difference of a component of a pixel in
  // 8 bits not considered to be an error, and the maximum fraction of the pixels
  // that can be different by more, such as because of different line rasterization.
  uint32_t tolerance;
  double max_different_fraction;
  // Where the render target cache of Direct3D 12 is known to read zeros instead of the part of
  // a render target after the end of the EDRAM. Compared only within the same backend.
  bool is_backend_dependent = false;
};

const Scene kScenes[] = {
    {"clear", SceneClear, 0, 0.0},
    {"rectangles", SceneRectangles, 1, 0.0},
    {"primitive_types", ScenePrimitiveTypes, 1, 0.005},
    {"indexed", SceneIndexed, 1, 0.0},
    {"depth_d24s8", [](Gpu& g) { return SceneDepth(g, DepthRenderTargetFormat::kD24S8); }, 1, 0.02},
    {"depth_d24fs8", [](Gpu& g) { return SceneDepth(g, DepthRenderTargetFormat::kD24FS8); }, 1,
     0.02},
    {"stencil", SceneStencil, 0, 0.0},
    {"blend_alpha_test", SceneBlendAlphaTest, 1, 0.005},
    {"multiple_render_targets", SceneMultipleRenderTargets, 1, 0.01},
    {"alias_2_10_10_10",
     [](Gpu& g) {
       return SceneColorAliasing(g, ColorRenderTargetFormat::k_2_10_10_10,
                                 ColorFormat::k_2_10_10_10, 4);
     },
     1, 0.0},
    {"alias_16_16_float",
     [](Gpu& g) {
       return SceneColorAliasing(g, ColorRenderTargetFormat::k_16_16_FLOAT,
                                 ColorFormat::k_16_16_FLOAT, 4);
     },
     1, 0.0},
    {"alias_32_float",
     [](Gpu& g) {
       return SceneColorAliasing(g, ColorRenderTargetFormat::k_32_FLOAT, ColorFormat::k_32_FLOAT,
                                 4);
     },
     1, 0.0},
    {"alias_64bpp",
     [](Gpu& g) {
       return SceneColorAliasing(g, ColorRenderTargetFormat::k_16_16_16_16_FLOAT,
                                 ColorFormat::k_16_16_16_16_FLOAT, 8);
     },
     1, 0.0},
    {"alias_depth_d24s8",
     [](Gpu& g) { return SceneDepthAliasing(g, DepthRenderTargetFormat::kD24S8); }, 1, 0.0},
    {"alias_depth_d24fs8",
     [](Gpu& g) { return SceneDepthAliasing(g, DepthRenderTargetFormat::kD24FS8); }, 1, 0.0},
    {"msaa_2x", [](Gpu& g) { return SceneMsaa(g, MsaaSamples::k2X); }, 1, 0.02},
    {"msaa_4x", [](Gpu& g) { return SceneMsaa(g, MsaaSamples::k4X); }, 1, 0.02},
    {"wraparound", SceneWraparound, 1, 0.0},
    {"render_to_texture", SceneRenderToTexture, 1, 0.0},
    {"texture_8_8_8_8",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_8_8_8_8, 4, 1, Endian::k8in32, false);
     },
     0, 0.0},
    {"texture_8_8_8_8_linear",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_8_8_8_8, 4, 1, Endian::k8in32, true);
     },
     2, 0.001},
    {"texture_5_6_5",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_5_6_5, 2, 1, Endian::k8in16, false);
     },
     1, 0.0},
    {"texture_1_5_5_5",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_1_5_5_5, 2, 1, Endian::k8in16, false);
     },
     1, 0.0},
    {"texture_4_4_4_4",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_4_4_4_4, 2, 1, Endian::k8in16, false);
     },
     1, 0.0},
    {"texture_8",
     [](Gpu& g) { return SceneTextureFormat(g, TextureFormat::k_8, 1, 1, Endian::kNone, false); },
     1, 0.0},
    {"texture_2_10_10_10",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_2_10_10_10, 4, 1, Endian::k8in32, false);
     },
     1, 0.0},
    {"texture_16_16_16_16_float",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_16_16_16_16_FLOAT, 8, 1, Endian::k8in16,
                                 false);
     },
     1, 0.0},
    {"texture_dxt1",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_DXT1, 8, 4, Endian::k8in16, false);
     },
     2, 0.0},
    {"texture_dxt4_5",
     [](Gpu& g) {
       return SceneTextureFormat(g, TextureFormat::k_DXT4_5, 16, 4, Endian::k8in16, false);
     },
     2, 0.0},
    {"texture_dxn",
     [](Gpu& g) { return SceneTextureFormat(g, TextureFormat::k_DXN, 16, 4, Endian::k8in16, false); },
     2, 0.0},
    {"tessellation_triangle_discrete",
     [](Gpu& g) {
       return SceneTessellation(g, PrimitiveType::kTrianglePatch, xenos::TessellationMode::kDiscrete,
                                3.0f);
     },
     1, 0.01},
    {"tessellation_triangle_continuous",
     [](Gpu& g) {
       return SceneTessellation(g, PrimitiveType::kTrianglePatch,
                                xenos::TessellationMode::kContinuous, 4.5f);
     },
     1, 0.01},
    {"tessellation_quad_continuous",
     [](Gpu& g) {
       return SceneTessellation(g, PrimitiveType::kQuadPatch, xenos::TessellationMode::kContinuous,
                                6.0f);
     },
     1, 0.01},
    {"occlusion_query", SceneOcclusionQuery, 0, 0.0},
    {"vertex_coherency", SceneVertexCoherency, 0, 0.0},
    {"memexport_vertex", [](Gpu& g) { return SceneVertexMemExport(g, false, false); }, 0, 0.0},
    {"memexport_vertex_indexed", [](Gpu& g) { return SceneVertexMemExport(g, true, false); }, 0,
     0.0},
    {"memexport_vertex_rasterized", [](Gpu& g) { return SceneVertexMemExport(g, false, true); }, 0,
     0.0},
    {"memexport_pixel", ScenePixelMemExport, 0, 0.0},
    {"memexport_to_vertices", SceneMemExportToVertices, 0, 0.0},
    {"many_draws", SceneManyDraws, 1, 0.0},
    {"repeated_resolve", SceneRepeatedResolve, 1, 0.0},
    {"edram_frame", SceneEdramFrame, 0, 0.0},
    {"edram_resident_1x", [](Gpu& g) { return SceneEdramResident(g, MsaaSamples::k1X); }, 0, 0.0},
    {"edram_resident_4x", [](Gpu& g) { return SceneEdramResident(g, MsaaSamples::k4X); }, 0, 0.0},
    {"edram_aspects_1x", [](Gpu& g) { return SceneEdramAspects(g, MsaaSamples::k1X); }, 0, 0.0},
    {"edram_aspects_4x", [](Gpu& g) { return SceneEdramAspects(g, MsaaSamples::k4X); }, 0, 0.0},
    {"edram_depth_precision", SceneEdramDepthPrecision, 1, 0.0},
    {"edram_random_1", [](Gpu& g) { return SceneEdramRandom(g, 1); }, 0, 0.0},
    {"edram_random_2", [](Gpu& g) { return SceneEdramRandom(g, 2); }, 0, 0.0},
    {"edram_random_3", [](Gpu& g) { return SceneEdramRandom(g, 3); }, 0, 0.0},
    {"edram_random_4", [](Gpu& g) { return SceneEdramRandom(g, 4); }, 0, 0.0},
    {"edram_random_5", [](Gpu& g) { return SceneEdramRandom(g, 5); }, 0, 0.0},
    {"edram_random_6", [](Gpu& g) { return SceneEdramRandom(g, 6); }, 0, 0.0},
    {"edram_random_7", [](Gpu& g) { return SceneEdramRandom(g, 7); }, 0, 0.0},
    {"edram_random_8", [](Gpu& g) { return SceneEdramRandom(g, 8); }, 0, 0.0},
    {"edram_random_9", [](Gpu& g) { return SceneEdramRandom(g, 9); }, 0, 0.0},
    {"edram_random_10", [](Gpu& g) { return SceneEdramRandom(g, 10); }, 0, 0.0},
    {"edram_random_11", [](Gpu& g) { return SceneEdramRandom(g, 11); }, 0, 0.0},
    {"edram_random_12", [](Gpu& g) { return SceneEdramRandom(g, 12); }, 0, 0.0},
    {"edram_random_13", [](Gpu& g) { return SceneEdramRandom(g, 13); }, 0, 0.0},
    {"edram_random_14", [](Gpu& g) { return SceneEdramRandom(g, 14); }, 0, 0.0},
    {"edram_random_15", [](Gpu& g) { return SceneEdramRandom(g, 15); }, 0, 0.0},
    {"edram_random_16", [](Gpu& g) { return SceneEdramRandom(g, 16); }, 0, 0.0},
    {"edram_random_17", [](Gpu& g) { return SceneEdramRandom(g, 17); }, 0, 0.0},
    {"edram_random_18", [](Gpu& g) { return SceneEdramRandom(g, 18); }, 0, 0.0},
    {"edram_random_19", [](Gpu& g) { return SceneEdramRandom(g, 19); }, 0, 0.0},
    {"edram_random_20", [](Gpu& g) { return SceneEdramRandom(g, 20); }, 0, 0.0},
    {"edram_random_21", [](Gpu& g) { return SceneEdramRandom(g, 21); }, 0, 0.0},
    {"edram_random_22", [](Gpu& g) { return SceneEdramRandom(g, 22); }, 0, 0.0},
    {"edram_random_23", [](Gpu& g) { return SceneEdramRandom(g, 23); }, 0, 0.0},
    {"edram_random_24", [](Gpu& g) { return SceneEdramRandom(g, 24); }, 0, 0.0},
    {"edram_wrapping_1", [](Gpu& g) { return SceneEdramRandom(g, 101, true); }, 0, 0.0, true},
    {"edram_wrapping_2", [](Gpu& g) { return SceneEdramRandom(g, 102, true); }, 0, 0.0, true},
    {"edram_wrapping_3", [](Gpu& g) { return SceneEdramRandom(g, 103, true); }, 0, 0.0, true},
    {"edram_wrapping_4", [](Gpu& g) { return SceneEdramRandom(g, 104, true); }, 0, 0.0, true},
    {"edram_wrapping_5", [](Gpu& g) { return SceneEdramRandom(g, 105, true); }, 0, 0.0, true},
    {"edram_wrapping_6", [](Gpu& g) { return SceneEdramRandom(g, 106, true); }, 0, 0.0, true},
    {"edram_wrapping_7", [](Gpu& g) { return SceneEdramRandom(g, 107, true); }, 0, 0.0, true},
    {"edram_wrapping_8", [](Gpu& g) { return SceneEdramRandom(g, 108, true); }, 0, 0.0, true},
    {"swap", SceneSwap, 1, 0.0},
};

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(file),
                              std::istreambuf_iterator<char>());
}

int Compare(const std::string& directories) {
  size_t comma = directories.find(',');
  if (comma == std::string::npos) {
    std::printf("Two directories are needed\n");
    return 2;
  }
  std::filesystem::path first = directories.substr(0, comma);
  std::filesystem::path second = directories.substr(comma + 1);
  int failure_count = 0;
  for (const Scene& scene : kScenes) {
    if ((scene.is_backend_dependent && REXCVAR_GET(test_compare_backends)) ||
        std::string(scene.name).find(REXCVAR_GET(test_filter)) == std::string::npos) {
      continue;
    }
    for (uint32_t i = 0;; ++i) {
      std::string name = std::string(scene.name) + "_" + std::to_string(i) + ".bin";
      bool first_exists = std::filesystem::exists(first / name);
      bool second_exists = std::filesystem::exists(second / name);
      if (!first_exists && !second_exists) {
        if (!i) {
          std::printf("%-32s MISSING\n", scene.name);
          ++failure_count;
        }
        break;
      }
      std::vector<uint8_t> a = ReadFile(first / name), b = ReadFile(second / name);
      if (a.size() != b.size()) {
        std::printf("%-32s FAILED: sizes %u and %u\n", name.c_str(), uint32_t(a.size()),
                    uint32_t(b.size()));
        ++failure_count;
        continue;
      }
      uint32_t max_difference = 0;
      size_t different = 0, beyond_tolerance = 0;
      for (size_t j = 0; j + 4 <= a.size(); j += 4) {
        uint32_t difference = 0;
        for (size_t k = 0; k < 4; ++k) {
          difference =
              std::max(difference, uint32_t(std::abs(int32_t(a[j + k]) - int32_t(b[j + k]))));
        }
        max_difference = std::max(max_difference, difference);
        different += difference != 0;
        beyond_tolerance += difference > scene.tolerance;
      }
      size_t count = std::max(a.size() / 4, size_t(1));
      double fraction = double(beyond_tolerance) / double(count);
      bool passed = fraction <= scene.max_different_fraction;
      failure_count += !passed;
      std::printf("%-36s %s: %.4f%% different, %.4f%% by more than %u, max %u\n", name.c_str(),
                  passed ? (different ? "ok" : "identical") : "FAILED",
                  double(different) * 100.0 / double(count), fraction * 100.0, scene.tolerance,
                  max_difference);
    }
  }
  std::printf("%d comparison failures\n", failure_count);
  return failure_count ? 1 : 0;
}

#if REX_PLATFORM_WIN32
// Overlays such as RivaTuner Statistics Server replace IDXGISwapChain::Present, and draw with
// the immediate context of the application, restoring its state afterwards. If the
// application draws from another thread at that time, both get broken.
namespace overlay {

namespace shaders {
#include "../../src/ui/shaders/bytecode/d3d11_5_0/guest_output_triangle_strip_rect_vs.h"
}  // namespace shaders
Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;
// Of the interface of Direct3D 10, which overlays may use on a Direct3D 11 device.
std::atomic<uint32_t> d3d10_working_count = 0;

using PresentFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
PresentFunction original_present = nullptr;
std::atomic<uint32_t> present_count = 0;
Microsoft::WRL::ComPtr<ID3D11Buffer> vertex_buffer;
Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_state;
Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_stencil_state;

HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* swap_chain, UINT sync_interval, UINT flags) {
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  if (SUCCEEDED(swap_chain->GetDevice(IID_PPV_ARGS(&device)))) {
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    if (!vertex_buffer) {
      D3D11_BUFFER_DESC buffer_desc = {4096, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
      device->CreateBuffer(&buffer_desc, nullptr, &vertex_buffer);
      D3D11_RASTERIZER_DESC rasterizer_desc = {};
      rasterizer_desc.FillMode = D3D11_FILL_SOLID;
      rasterizer_desc.CullMode = D3D11_CULL_NONE;
      rasterizer_desc.ScissorEnable = TRUE;
      device->CreateRasterizerState(&rasterizer_desc, &rasterizer_state);
      D3D11_DEPTH_STENCIL_DESC depth_stencil_desc = {};
      device->CreateDepthStencilState(&depth_stencil_desc, &depth_stencil_state);
    }
    Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
    swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> back_buffer_rtv;
    device->CreateRenderTargetView(back_buffer.Get(), nullptr, &back_buffer_rtv);
    // One pixel, for the presenter to notice that something is drawn.
    if (!vertex_shader) {
      device->CreateVertexShader(shaders::guest_output_triangle_strip_rect_vs,
                                 sizeof(shaders::guest_output_triangle_strip_rect_vs), nullptr,
                                 &vertex_shader);
    }
    Microsoft::WRL::ComPtr<ID3D11VertexShader> old_vertex_shader;
    context->VSGetShader(&old_vertex_shader, nullptr, nullptr);
    context->VSSetShader(vertex_shader.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->VSSetShader(old_vertex_shader.Get(), nullptr, 0);
    Microsoft::WRL::ComPtr<ID3D10Device> d3d10_device;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&d3d10_device)))) {
      // Silently does nothing if the active context state doesn't allow Direct3D 10.
      D3D10_VIEWPORT d3d10_viewports[D3D10_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
      UINT d3d10_viewport_count = D3D10_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
      d3d10_device->RSGetViewports(&d3d10_viewport_count, d3d10_viewports);
      if (d3d10_viewport_count == 1 && d3d10_viewports[0].Width > 1) {
        ++d3d10_working_count;
      }
    }
    // Many short batches, for the application to have the time to do something meanwhile.
    for (uint32_t i = 0; i < 50; ++i) {
      ID3D11RenderTargetView* old_rtvs[4] = {};
      Microsoft::WRL::ComPtr<ID3D11DepthStencilView> old_dsv;
      context->OMGetRenderTargets(4, old_rtvs, &old_dsv);
      Microsoft::WRL::ComPtr<ID3D11RasterizerState> old_rasterizer_state;
      context->RSGetState(&old_rasterizer_state);
      Microsoft::WRL::ComPtr<ID3D11DepthStencilState> old_depth_stencil_state;
      UINT old_stencil_ref = 0;
      context->OMGetDepthStencilState(&old_depth_stencil_state, &old_stencil_ref);
      Microsoft::WRL::ComPtr<ID3D11Buffer> old_vertex_buffer;
      UINT old_stride = 0, old_offset = 0;
      context->IAGetVertexBuffers(0, 1, &old_vertex_buffer, &old_stride, &old_offset);
      D3D11_RECT old_scissors[16];
      UINT old_scissor_count = 16;
      context->RSGetScissorRects(&old_scissor_count, old_scissors);

      const UINT stride = 16, offset = 0;
      const D3D11_RECT scissor = {0, 0, 1, 1};
      context->OMSetRenderTargets(1, back_buffer_rtv.GetAddressOf(), nullptr);
      context->RSSetState(rasterizer_state.Get());
      context->OMSetDepthStencilState(depth_stencil_state.Get(), 0);
      context->IASetVertexBuffers(0, 1, vertex_buffer.GetAddressOf(), &stride, &offset);
      context->RSSetScissorRects(1, &scissor);
      std::this_thread::yield();

      context->OMSetRenderTargets(4, old_rtvs, old_dsv.Get());
      for (ID3D11RenderTargetView* rtv : old_rtvs) {
        if (rtv) {
          rtv->Release();
        }
      }
      context->RSSetState(old_rasterizer_state.Get());
      context->OMSetDepthStencilState(old_depth_stencil_state.Get(), old_stencil_ref);
      context->IASetVertexBuffers(0, 1, old_vertex_buffer.GetAddressOf(), &old_stride,
                                  &old_offset);
      context->RSSetScissorRects(old_scissor_count, old_scissors);
    }
  }
  ++present_count;
  return original_present(swap_chain, sync_interval, flags);
}

// The method table is shared by all swap chains, so it's taken from a temporary one.
bool Install() {
  HMODULE library = LoadLibraryW(L"d3d11.dll");
  auto create = library ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(
                              reinterpret_cast<void*>(
                                  GetProcAddress(library, "D3D11CreateDeviceAndSwapChain")))
                        : nullptr;
  HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr,
                                nullptr, nullptr);
  if (!create || !window) {
    return false;
  }
  DXGI_SWAP_CHAIN_DESC desc = {};
  desc.BufferDesc.Width = desc.BufferDesc.Height = 16;
  desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.OutputWindow = window;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  Microsoft::WRL::ComPtr<IDXGISwapChain> swap_chain;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  bool is_installed = false;
  for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    if (FAILED(create(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &swap_chain,
                      &device, nullptr, nullptr))) {
      continue;
    }
    void** present = &(*reinterpret_cast<void***>(swap_chain.Get()))[8];
    DWORD old_protection;
    if (VirtualProtect(present, sizeof(void*), PAGE_EXECUTE_READWRITE, &old_protection)) {
      original_present = reinterpret_cast<PresentFunction>(*present);
      *present = reinterpret_cast<void*>(&Present);
      VirtualProtect(present, sizeof(void*), old_protection, &old_protection);
      is_installed = true;
    }
    break;
  }
  swap_chain.Reset();
  device.Reset();
  DestroyWindow(window);
  return is_installed;
}

void Release() {
  vertex_buffer.Reset();
  rasterizer_state.Reset();
  depth_stencil_state.Reset();
  vertex_shader.Reset();
}

}  // namespace overlay
#endif

// Presents frames from a thread like the guest does, while changing the size of the
// window, with a dialog on top.
int TestWindow(const std::string& backend, uint32_t frame_count) {
  ui::SDLWindowedAppContext app_context;
  if (!app_context.Initialize()) {
    std::printf("Failed to initialize the windowing\n");
    return 2;
  }
  Gpu gpu;
  if (!gpu.Initialize(backend, &app_context)) {
    std::printf("Failed to initialize the %s backend\n", backend.c_str());
    return 2;
  }
#if REX_PLATFORM_WIN32
  if (REXCVAR_GET(test_overlay) && !overlay::Install()) {
    std::printf("Failed to install the test overlay\n");
    return 2;
  }
#endif
  int result = 2;
  {
    std::unique_ptr<ui::Window> window =
        ui::Window::Create(app_context, "GPU backend test", 640, 480);
    if (!window || !window->Open()) {
      std::printf("Failed to open a window\n");
      return 2;
    }
    ui::Presenter* presenter = gpu.graphics().presenter();
    std::unique_ptr<ui::ImmediateDrawer> immediate_drawer =
        gpu.graphics().provider()->CreateImmediateDrawer();
    if (!immediate_drawer) {
      std::printf("Failed to create the immediate drawer\n");
      return 2;
    }
    immediate_drawer->SetPresenter(presenter);
    auto imgui_drawer = std::make_unique<ui::ImGuiDrawer>(window.get(), 64);
    imgui_drawer->SetPresenterAndImmediateDrawer(presenter, immediate_drawer.get());
    // Deletes itself when closed, or is closed by the drawer.
    ui::ImGuiDialog::ShowMessageBox(imgui_drawer.get(), "Dialog", "Drawn by the immediate drawer");
    window->SetPresenter(presenter);

    std::thread guest([&]() {
      g_scene = "window";
      auto start = std::chrono::steady_clock::now();
      for (uint32_t i = 0; i < frame_count; ++i) {
        if (REXCVAR_GET(test_overlay) && i < 40) {  // Takes memory every time.
          SceneManyDraws(gpu);
        }
        SceneSwap(gpu);
        if (i == frame_count / 4) {
          app_context.CallInUIThreadSynchronous([&]() { window->SetFullscreen(true); });
        } else if (i == frame_count / 2) {
          app_context.CallInUIThreadSynchronous([&]() { window->SetFullscreen(false); });
        }
        // As fast as possible at first.
        if (i > frame_count / 2) {
          std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
      }
      std::printf("%u frames in %.3f s\n", frame_count,
                  std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
      app_context.CallInUIThread([&]() { app_context.QuitFromUIThread(); });
    });
    result = app_context.RunMainMessageLoop();
    guest.join();
    window->SetPresenter(nullptr);
    imgui_drawer.reset();
    immediate_drawer.reset();
  }
#if REX_PLATFORM_WIN32
  if (REXCVAR_GET(test_overlay)) {
    uint32_t count = overlay::present_count;
    std::printf("%u presents with the overlay, %d differences\n", count, g_failure_count);
    std::printf("The Direct3D 10 interface works in %u of them\n",
                overlay::d3d10_working_count.load());
    if (!count) {
      ++g_failure_count;
    }
    overlay::Release();
  }
#endif
  gpu.Shutdown();
  std::printf("%s: window test %s\n", backend.c_str(), g_failure_count || result ? "FAILED" : "passed");
  return g_failure_count || result ? 1 : 0;
}

// For knowing what happened from the output of an automated run.
void PrintStack() {
#if REX_PLATFORM_WIN32
  void* frames[48];
  USHORT count = CaptureStackBackTrace(1, 48, frames, nullptr);
  HANDLE process = GetCurrentProcess();
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
  SymInitialize(process, nullptr, TRUE);
  for (USHORT i = 0; i < count; ++i) {
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<const char*>(frames[i]), &module)) {
      GetModuleFileNameA(module, path, MAX_PATH);
    }
    const char* name = std::strrchr(path, '\\');
    alignas(SYMBOL_INFO) char symbol_buffer[sizeof(SYMBOL_INFO) + 512] = {};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(symbol_buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 511;
    DWORD64 displacement = 0;
    bool has_symbol = SymFromAddr(process, DWORD64(frames[i]), &displacement, symbol);
    std::fprintf(stderr, "  %s+0x%llX %s+0x%llX\n", name ? name + 1 : path,
                 static_cast<unsigned long long>(uintptr_t(frames[i]) - uintptr_t(module)),
                 has_symbol ? symbol->Name : "?", static_cast<unsigned long long>(displacement));
  }
#endif
  std::fflush(stdout);
  std::fflush(stderr);
}

void InstallCrashReport() {
  std::set_terminate([] {
    std::fprintf(stderr, "FATAL: terminated\n");
    if (std::exception_ptr exception = std::current_exception()) {
      try {
        std::rethrow_exception(exception);
      } catch (const std::exception& e) {
        std::fprintf(stderr, "FATAL: exception: %s\n", e.what());
      } catch (...) {
        std::fprintf(stderr, "FATAL: unknown exception\n");
      }
    }
    std::abort();
  });
  std::signal(SIGABRT, [](int) {
    std::fprintf(stderr, "FATAL: aborted\n");
    PrintStack();
  });
#if REX_PLATFORM_WIN32
  SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* exception) -> LONG {
    std::fprintf(stderr, "FATAL: exception %08lX at %p\n",
                 exception->ExceptionRecord->ExceptionCode,
                 exception->ExceptionRecord->ExceptionAddress);
    PrintStack();
    return EXCEPTION_EXECUTE_HANDLER;
  });
#endif
}

int Main(int argc, char** argv) {
  InstallCrashReport();
  std::vector<std::string> arguments(argv, argv + argc);
  // Exact data is needed in the guest memory.
  arguments.insert(arguments.begin() + 1,
                   {"--readback_resolve=full", "--readback_memexport_fast=false"});
  std::vector<char*> argument_pointers;
  for (std::string& argument : arguments) {
    argument_pointers.push_back(argument.data());
  }
  rex::cvar::Init(int(argument_pointers.size()), argument_pointers.data());
  rex::cvar::ApplyEnvironment();
  if (!REXCVAR_GET(test_compare).empty()) {
    return Compare(REXCVAR_GET(test_compare));
  }
  rex::LogConfig log_config;
  log_config.log_file = "gpu_backend_test.log";
  log_config.default_level = spdlog::level::debug;
  log_config.flush_level = spdlog::level::debug;
  rex::InitLogging(log_config);

  std::string backend = REXCVAR_GET(test_backend);
  std::filesystem::path output = REXCVAR_GET(test_output);
  if (!output.empty()) {
    std::filesystem::create_directories(output);
  }
  if (REXCVAR_GET(test_window)) {
    return TestWindow(backend, uint32_t(REXCVAR_GET(test_window)));
  }
  Gpu gpu;
  if (!gpu.Initialize(backend)) {
    std::printf("Failed to initialize the %s backend\n", backend.c_str());
    return 2;
  }
  // Defined by the plugin.
  // The latter are what the scale is set with by the application.
  for (const char* flag : {"resolution_scale", "draw_resolution_scale_x"}) {
    g_scale = std::max(g_scale, uint32_t(std::atoi(rex::cvar::GetFlagByName(flag).c_str())));
  }
  if (!REXCVAR_GET(test_shader_storage).empty()) {
    gpu.graphics().InitializeShaderStorage(REXCVAR_GET(test_shader_storage), 0x54455354, true);
  }
  if (REXCVAR_GET(test_transfer_benchmark)) {
    int result = TransferBenchmark(gpu, uint32_t(REXCVAR_GET(test_transfer_benchmark)));
    gpu.Shutdown();
    return result;
  }
  if (REXCVAR_GET(test_frame_benchmark)) {
    int result = FrameBenchmark(gpu, uint32_t(REXCVAR_GET(test_frame_benchmark)));
    gpu.Shutdown();
    return result;
  }
  if (REXCVAR_GET(test_draw_benchmark)) {
    int result = DrawBenchmark(gpu, uint32_t(REXCVAR_GET(test_draw_benchmark)));
    gpu.Shutdown();
    return result;
  }
  int scene_count = 0, failed_scene_count = 0;
  for (const Scene& scene : kScenes) {
    if (std::string(scene.name).find(REXCVAR_GET(test_filter)) == std::string::npos) {
      continue;
    }
    g_scene = scene.name;
    int failure_count_before = g_failure_count;
    g_scene_failure_count = 0;
    Outputs outputs = scene.function(gpu);
    ++scene_count;
    failed_scene_count += g_failure_count != failure_count_before;
    std::printf("%-32s %s\n", scene.name,
                g_failure_count != failure_count_before ? "FAILED" : "passed");
    std::fflush(stdout);
    if (!output.empty()) {
      for (size_t i = 0; i < outputs.size(); ++i) {
        std::ofstream file(output / (std::string(scene.name) + "_" + std::to_string(i) + ".bin"),
                           std::ios::binary);
        file.write(reinterpret_cast<const char*>(
                       gpu.memory().TranslateVirtual(outputs[i].address)),
                   outputs[i].size);
      }
    }
    gpu.FreeSceneAllocations();
  }
  std::printf("%s: %d of %d scenes passed\n", backend.c_str(), scene_count - failed_scene_count,
              scene_count);
  std::fflush(stdout);
  gpu.Shutdown();
  return failed_scene_count ? 1 : 0;
}

}  // namespace

#ifdef _MSC_VER
// rex::filesystem gets the path of the executable from the C runtime, which only has the
// wide one in programs with a wide entry point.
int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> arguments;
  std::vector<char*> argument_pointers;
  for (int i = 0; i < argc; ++i) {
    arguments.push_back(rex::path_to_utf8(std::filesystem::path(argv[i])));
  }
  for (std::string& argument : arguments) {
    argument_pointers.push_back(argument.data());
  }
  return Main(argc, argument_pointers.data());
}
#else
int main(int argc, char** argv) {
  return Main(argc, argv);
}
#endif
