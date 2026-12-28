/**
 * @file        tests/gpu/d3d11_unit_test.cpp
 * @brief       Tests of the parts of the Direct3D 11 backend usable without a title.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * With --warp, uses the software adapter for the tests needing a device, and with
 * --no_device, skips them.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <rex/graphics/d3d11/dxbc_shader_model_5_0.h>
#include <rex/graphics/d3d11/dxbc_util.h>
#include <rex/graphics/d3d11/edram_tracker.h>
#include <rex/graphics/d3d11/optimizations.h>
#include <rex/graphics/d3d11/scaled_resolve_memory.h>
#include <rex/graphics/d3d11/shader_storage.h>
#include <rex/graphics/gpu_telemetry.h>
#include <rex/logging.h>
#include <rex/ui/d3d11/adapter_selection.h>
#include <rex/ui/d3d11/d3d11_api.h>
#include <rex/ui/d3d11/d3d11_fsr.h>

using namespace rex::graphics;
using namespace rex::graphics::d3d11;
using Microsoft::WRL::ComPtr;

namespace {

#include "graphics/shaders/bytecode/d3d12_5_1/resolve_downscale_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/resolve_fast_32bpp_1x2xmsaa_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/resolve_full_32bpp_scaled_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/resolve_full_64bpp_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/texture_load_128bpb_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/texture_load_32bpb_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/texture_load_32bpb_scaled_cs.h"
#include "graphics/shaders/bytecode/d3d12_5_1/texture_load_dxt1_rgba8_cs.h"

#include "fsr_reference_cs.h"

int g_failure_count = 0;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      ++g_failure_count;                                                    \
      std::printf("FAILED %s:%d: %s\n", __FUNCTION__, __LINE__, #condition); \
    }                                                                       \
  } while (false)

#include "edram_tracker_test.inc"

struct Bytecode {
  const char* name;
  const void* code;
  size_t size;
};
#define SHADER(name) \
  Bytecode { #name, name, sizeof(name) }
const Bytecode kShaderModel5_1Shaders[] = {
    SHADER(resolve_downscale_cs),
    SHADER(resolve_fast_32bpp_1x2xmsaa_cs),
    SHADER(resolve_full_32bpp_scaled_cs),
    SHADER(resolve_full_64bpp_cs),
    SHADER(texture_load_128bpb_cs),
    SHADER(texture_load_32bpb_cs),
    SHADER(texture_load_32bpb_scaled_cs),
    SHADER(texture_load_dxt1_rgba8_cs),
};

void TestAdapterSelection() {
  using rex::ui::d3d11::AdapterCandidate;
  using rex::ui::d3d11::SelectAdapter;
  const std::vector<AdapterCandidate> gpus = {{"AMD Radeon RX 5700 XT", false},
                                              {"NVIDIA GeForce GTX 570", false},
                                              {"Microsoft Basic Render Driver", true}};
  const std::vector<size_t> fastest_first = {0, 1, 2};
  auto all = [](size_t) { return true; };
  auto select = [&](const char* name, int32_t index) {
    return SelectAdapter(gpus, fastest_first, name, index, all);
  };
  // By name, even though another GPU is the high-performance one.
  CHECK(select("GTX 570", -1) == 1);
  CHECK(select("gtx 570", 0) == 1);
  CHECK(select("5700", -1) == 0);
  CHECK(!select("GTX 580", -1));
  CHECK(!SelectAdapter(gpus, fastest_first, "GTX 570", -1, [](size_t i) { return i != 1; }));
  CHECK(select("", 1) == 1);
  CHECK(!select("", 3));
  CHECK(!SelectAdapter(gpus, fastest_first, "", 1, [](size_t i) { return i != 1; }));
  CHECK(select("", -2) == 2);
  CHECK(select("", -1) == 0);
  CHECK(SelectAdapter(gpus, {1, 0, 2}, "", -1, all) == 1);
  CHECK(SelectAdapter(gpus, {}, "", -1, all) == 0);
  CHECK(!SelectAdapter({gpus[2]}, {0}, "", -1, all));
}

void TestOptimizationSwitches() {
  CHECK(Optimizations::Parse("").ToString() == "none");
  CHECK(Optimizations::Parse("none").ToString() == "none");
  CHECK(Optimizations::Parse("lazy, stencil").ToString() == "lazy,stencil");
  Optimizations all = Optimizations::Parse("all");
  CHECK(all.clear && all.overwrite && all.lazy && all.stencil && all.known && all.batching &&
        all.extent && all.resolve && all.shaders && all.memory && all.direct && all.readahead &&
        all.cbuffers && all.prewarm);
  Optimizations without_lazy = Optimizations::Parse("all,-lazy");
  CHECK(!without_lazy.lazy && without_lazy.stencil && without_lazy.memory);
  CHECK(Optimizations::Parse("all,none").ToString() == "none");
  CHECK(Optimizations::Parse("v0.2").ToString() ==
        "clear,overwrite,lazy,stencil,known,batching,extent,resolve,shaders,memory");
  CHECK(all.repeat);
  // A typo must be reported, not measured as if the optimization was on.
  std::string unknown;
  CHECK(Optimizations::Parse("lazy,stensil,-foo", &unknown).ToString() == "lazy");
  CHECK(unknown == "stensil,foo");
}

void TestShaderStorage() {
  std::filesystem::path directory =
      std::filesystem::temp_directory_path() / "rex_d3d11_shader_storage_test";
  std::error_code error;
  std::filesystem::remove_all(directory, error);
  std::filesystem::path path = directory / "nested" / "title.rxd11";
  std::vector<ShaderStorage::Shader> shaders;
  const uint32_t ucode_a[] = {1, 2, 3, 4, 5, 6}, ucode_b[] = {7, 8, 9};
  uint64_t hash_a = ShaderStorage::HashUcode(ucode_a, 6);
  uint64_t hash_b = ShaderStorage::HashUcode(ucode_b, 3);
  using Result = ShaderStorage::OpenResult;
  auto fill = [&](ShaderStorage& storage) {
    storage.StoreShader(hash_a, xenos::ShaderType::kVertex, ucode_a, 6);
    storage.StoreModification(hash_a, 10);
    storage.StoreModification(hash_a, 11);
    storage.StoreModification(hash_a, 10);
    storage.StoreShader(hash_b, xenos::ShaderType::kPixel, ucode_b, 3);
    storage.StoreShader(hash_b, xenos::ShaderType::kPixel, ucode_b, 3);
    storage.StoreModification(hash_b, 20);
    // The microcode is unknown.
    storage.StoreModification(12345, 30);
    storage.StorePipeline(ucode_a, 6);
    storage.StorePipeline(ucode_b, 3);
    storage.StorePipeline(ucode_a, 6);
  };
  {
    ShaderStorage storage;
    CHECK(storage.Open(path, 1, 100, shaders) == Result::kCreated);
    CHECK(shaders.empty());
    fill(storage);
  }
  uint64_t full_size = std::filesystem::file_size(path);
  {
    ShaderStorage storage;
    std::vector<ShaderStorage::Pipeline> pipelines;
    CHECK(storage.Open(path, 1, 100, shaders, &pipelines) == Result::kLoaded);
    CHECK(pipelines.size() == 2 && pipelines[0] == std::vector<uint32_t>(ucode_a, ucode_a + 6) &&
          pipelines[1] == std::vector<uint32_t>(ucode_b, ucode_b + 3));
    CHECK(shaders.size() == 2);
    if (shaders.size() == 2) {
      CHECK(shaders[0].ucode_hash == hash_a && shaders[0].type == xenos::ShaderType::kVertex);
      CHECK(shaders[0].ucode == std::vector<uint32_t>(ucode_a, ucode_a + 6));
      CHECK(shaders[0].modifications == std::vector<uint64_t>({10, 11}));
      CHECK(shaders[1].ucode_hash == hash_b && shaders[1].type == xenos::ShaderType::kPixel);
      CHECK(shaders[1].modifications == std::vector<uint64_t>({20}));
    }
    // Everything is already there.
    fill(storage);
  }
  CHECK(std::filesystem::file_size(path) == full_size);

  // Cut in the middle of every record and at every other position.
  std::vector<char> contents(full_size);
  std::ifstream(path, std::ios::binary).read(contents.data(), std::streamsize(full_size));
  size_t previous_count = 0;
  for (uint64_t size = 0; size < full_size; size += 3) {
    std::ofstream(path, std::ios::binary | std::ios::trunc)
        .write(contents.data(), std::streamsize(size));
    ShaderStorage storage;
    Result result = storage.Open(path, 1, 100, shaders);
    CHECK(result == Result::kInvalidated || result == Result::kRecovered ||
          result == Result::kLoaded);
    size_t count = 0;
    for (const ShaderStorage::Shader& shader : shaders) {
      count += 1 + shader.modifications.size();
    }
    CHECK(count >= previous_count);
    previous_count = count;
    // Must be usable and complete after refilling.
    fill(storage);
    storage.Close();
    CHECK(std::filesystem::file_size(path) == full_size);
    CHECK(storage.Open(path, 1, 100, shaders) == Result::kLoaded && shaders.size() == 2);
  }
  // Damage of every byte must be detected, and must never be a crash.
  for (uint64_t i = 0; i < full_size; ++i) {
    std::vector<char> damaged = contents;
    damaged[i] = char(damaged[i] ^ 0x40);
    std::ofstream(path, std::ios::binary | std::ios::trunc)
        .write(damaged.data(), std::streamsize(full_size));
    ShaderStorage storage;
    Result result = storage.Open(path, 1, 100, shaders);
    CHECK(result == Result::kInvalidated || result == Result::kRecovered);
  }
  // Another version or configuration.
  std::ofstream(path, std::ios::binary | std::ios::trunc)
      .write(contents.data(), std::streamsize(full_size));
  {
    ShaderStorage storage;
    CHECK(storage.Open(path, 2, 100, shaders) == Result::kInvalidated && shaders.empty());
    fill(storage);
    storage.Close();
    CHECK(storage.Open(path, 2, 100, shaders) == Result::kLoaded && shaders.size() == 2);
    CHECK(storage.Open(path, 2, 101, shaders) == Result::kInvalidated && shaders.empty());
  }
  std::filesystem::remove_all(directory, error);
}

void TestTelemetry() {
  std::vector<float> times(1000, 10.0f);
  // Ten slow frames.
  std::fill(times.begin(), times.begin() + 10, 50.0f);
  times[0] = 100.0f;
  GpuTelemetry::FrameTimeStatistics statistics =
      GpuTelemetry::CalculateFrameTimeStatistics(times);
  auto is_near = [](double a, double b) { return std::abs(a - b) < 0.001; };
  CHECK(statistics.frame_count == 1000);
  CHECK(is_near(statistics.average_ms, 10.45));
  CHECK(is_near(statistics.average_fps, 1000.0 / 10.45));
  CHECK(is_near(statistics.p50_ms, 10.0) && is_near(statistics.p95_ms, 10.0));
  CHECK(is_near(statistics.p99_ms, 10.0) && is_near(statistics.p99_9_ms, 50.0));
  CHECK(is_near(statistics.max_ms, 100.0));
  CHECK(is_near(statistics.low_1_percent_fps, 1000.0 / 55.0));
  CHECK(is_near(statistics.low_0_1_percent_fps, 10.0));
  CHECK(GpuTelemetry::CalculateFrameTimeStatistics({}).frame_count == 0);

  GpuTelemetry telemetry;
  telemetry.Initialize({{"quoted \"name\"", "a\\b"}});
  telemetry.Add(GpuTelemetry::kDraws, 5);
  telemetry.EndFrame();
  telemetry.Add(GpuTelemetry::kDraws, 7);
  CHECK(telemetry.GetTotal(GpuTelemetry::kDraws) == 12);
  std::string json = telemetry.BuildJsonSummary();
  CHECK(json.find("\"quoted \\\"name\\\"\": \"a\\\\b\"") != std::string::npos);
  CHECK(json.find("\"draws\": 5") != std::string::npos);
}

void TestShaderConversion(ID3D11Device* device) {
  std::vector<uint32_t> converted;
  std::string error;
  for (const Bytecode& shader : kShaderModel5_1Shaders) {
    bool is_converted = ConvertDxbcToShaderModel5_0(shader.code, shader.size, converted, error);
    if (!is_converted) {
      std::printf("%s: %s\n", shader.name, error.c_str());
    }
    CHECK(is_converted);
    CHECK(converted.size() > 8 && converted[6] == converted.size() * sizeof(uint32_t));
    if (is_converted && device) {
      ComPtr<ID3D11ComputeShader> compute_shader;
      // The runtime validates the checksum and the program.
      HRESULT result = device->CreateComputeShader(
          converted.data(), converted.size() * sizeof(uint32_t), nullptr, &compute_shader);
      if (FAILED(result)) {
        std::printf("%s: %08X\n", shader.name, uint32_t(result));
      }
      CHECK(SUCCEEDED(result));
    }
    // Damaged input must be handled without reading beyond the end.
    std::vector<uint8_t> copy(static_cast<const uint8_t*>(shader.code),
                              static_cast<const uint8_t*>(shader.code) + shader.size);
    for (size_t size = 0; size < shader.size; size += 97) {
      std::vector<uint8_t> truncated(copy.begin(), copy.begin() + ptrdiff_t(size));
      CHECK(!ConvertDxbcToShaderModel5_0(truncated.data(), truncated.size(), converted, error));
      CHECK(
          !ConvertMemExportVertexShaderToCompute(truncated.data(), truncated.size(), converted, error));
    }
  }
  for (bool is_uint : {false, true}) {
    BuildConstantColorPixelShader(is_uint, converted);
    CHECK(!converted.empty());
    if (device) {
      ComPtr<ID3D11PixelShader> pixel_shader;
      CHECK(SUCCEEDED(device->CreatePixelShader(
          converted.data(), converted.size() * sizeof(uint32_t), nullptr, &pixel_shader)));
    }
  }
}

#include "fsr_test.inc"

void TestScaledResolveMemory(ID3D11Device* device, ID3D11DeviceContext* context) {
  constexpr uint32_t kPage = 65536;
  ScaledResolveMemory memory(device, context, 2, 2);
  auto fill = [&](uint32_t start, uint32_t length, uint32_t value) {
    ID3D11UnorderedAccessView* uav = memory.GetUAV(start, length, 2);
    CHECK(uav != nullptr);
    if (uav) {
      const UINT values[4] = {value, value, value, value};
      context->ClearUnorderedAccessViewUint(uav, values);
    }
  };
  auto read = [&](uint32_t address) -> uint32_t {
    ID3D11ShaderResourceView* srv = memory.GetSRV(address, 16, 2);
    if (!srv) {
      return 0xBADBAD;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    srv->GetDesc(&desc);
    CHECK(desc.Buffer.NumElements == 16);
    ComPtr<ID3D11Resource> resource;
    srv->GetResource(&resource);
    D3D11_BUFFER_DESC staging_desc = {};
    staging_desc.ByteWidth = 16;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    device->CreateBuffer(&staging_desc, nullptr, &staging);
    D3D11_BOX box = {desc.Buffer.FirstElement * 4, 0, 0, desc.Buffer.FirstElement * 4 + 16, 1, 1};
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, resource.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      return 0xBADBAD;
    }
    uint32_t value;
    std::memcpy(&value, mapped.pData, sizeof(value));
    context->Unmap(staging.Get(), 0);
    return value;
  };
  fill(kPage, kPage, 1);
  fill(kPage * 4, kPage, 2);
  fill(kPage * 6 + 4096, 8192, 3);
  CHECK(memory.buffer_count() == 3);
  CHECK(memory.allocated_bytes() == uint64_t(kPage) * 4 * 3);
  CHECK(read(kPage) == 1 && read(kPage * 5 - 16) == 2);
  CHECK(read(kPage * 6 + 4096) == 3 && read(kPage * 6) == 0 && read(kPage * 6 + 12288) == 0);
  CHECK(memory.buffer_count() == 3);
  // Overlapping two of them partially.
  fill(kPage * 4 + kPage / 2, kPage * 2, 4);
  CHECK(memory.buffer_count() == 2 && memory.merge_count() == 2);
  CHECK(memory.allocated_bytes() == uint64_t(kPage) * 4 * 4);
  CHECK(read(kPage * 4) == 2 && read(kPage * 4 + kPage / 2) == 4);
  CHECK(read(kPage * 6 + 4096) == 4 && read(kPage * 6 + kPage / 2) == 0);
  CHECK(read(kPage) == 1);
  // Touching is not overlapping.
  fill(kPage * 2, kPage, 5);
  CHECK(memory.buffer_count() == 3 && read(kPage) == 1);
  // The end of the memory, and beyond it.
  fill(0x20000000 - 4096, 4096, 6);
  CHECK(read(0x20000000 - 16) == 6);
  CHECK(!memory.GetUAV(0x20000000 - 4096, 8192, 2));
  CHECK(!memory.GetSRV(0x20000000, 16, 2) && !memory.GetSRV(0, 0, 2));
  CHECK(memory.GetRawSRV(kPage, kPage) != nullptr);
  CHECK(memory.GetSRV(kPage, kPage, 3) && memory.GetSRV(kPage, kPage, 4));
  memory.Clear();
  CHECK(!memory.buffer_count() && !memory.allocated_bytes() && read(kPage) == 0);
}

}  // namespace

int main(int argc, char** argv) {
  bool use_warp = false, use_device = true;
  for (int i = 1; i < argc; ++i) {
    use_warp |= !std::strcmp(argv[i], "--warp");
    use_device &= std::strcmp(argv[i], "--no_device") != 0;
  }
  rex::InitLogging();

  TestShaderStorage();
  TestTelemetry();
  TestOptimizationSwitches();
  TestAdapterSelection();
  TestEdramTracker();
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  if (use_device) {
    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
    auto create_device = d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void*>(
                                     GetProcAddress(d3d11, "D3D11CreateDevice")))
                               : nullptr;
    const D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
    HRESULT result = E_FAIL;
    // With the debug layer if it's installed.
    for (UINT flags : {UINT(D3D11_CREATE_DEVICE_DEBUG), UINT(0)}) {
      if (create_device && FAILED(result)) {
        result = create_device(nullptr, use_warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                               nullptr, flags, &feature_level, 1, D3D11_SDK_VERSION, &device,
                               nullptr, &context);
        if (SUCCEEDED(result)) {
          std::printf("Direct3D 11 device: %s%s\n", use_warp ? "WARP" : "hardware",
                      flags ? ", with the debug layer" : "");
        }
      }
    }
    CHECK(SUCCEEDED(result));
  }
  TestShaderConversion(device.Get());
  if (device) {
    TestScaledResolveMemory(device.Get(), context.Get());
    TestFsr(device.Get(), context.Get());
  }
  std::printf("%s: %d failures\n", g_failure_count ? "FAILED" : "Passed", g_failure_count);
  return g_failure_count ? 1 : 0;
}
