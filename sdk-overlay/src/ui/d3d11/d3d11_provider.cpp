/**
 ******************************************************************************
 * ShiftGlue: Direct3D 11 UI backend                                          *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <optional>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/ui/d3d11/adapter_selection.h>
#include <rex/ui/d3d11/d3d11_immediate_drawer.h>
#include <rex/ui/d3d11/d3d11_presenter.h>
#include <rex/ui/d3d11/d3d11_provider.h>

REXCVAR_DEFINE_BOOL(d3d11_debug, false, "UI/D3D11",
                    "Enable the Direct3D 11 debug layer (needs the Graphics Tools optional "
                    "feature; created without it if missing)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_STRING(d3d11_adapter_name, "", "UI/D3D11",
                      "Use the first adapter with this in its name, such as GTX 570, instead of "
                      "d3d11_adapter. It's an error if there's none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(d3d11_adapter, -1, "UI/D3D11",
                     "Index of the DXGI adapter to use (-1 for any physical, the "
                     "high-performance one first; -2 for WARP)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_STRING(d3d11_hardware_profile, "off", "UI/D3D11",
                      "Experimental hardware policy: off, auto, residency-auto, gf110, rdna1, rdna2. Explicit profiles are A/B overrides")
    .allowed({"off", "auto", "residency-auto", "gf110", "rdna1", "rdna2"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_STRING(d3d11_feature_level, "profile", "UI/D3D11",
                      "Direct3D 11 feature level policy. 11_0: request only the feature level "
                      "11_0 and use no optional features, on every GPU, so what's drawn is what a "
                      "Fermi or TeraScale 2 GPU would be asked to draw. max: allow the feature "
                      "level 11_1 and optional features where the device has them; profile: allow modern features only for RDNA2")
    .allowed({"11_0", "max", "profile"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(d3d11_present_rtss_auto, false, "UI/D3D11",
                    "Select shared presentation context if RTSS is already loaded")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(d3d11_present_separate_state, true, "UI/D3D11",
                    "Present with a separate context state, so overlays drawing with the context "
                    "can't change the state used for rendering. Disabling this is only for "
                    "overlays that don't work otherwise, and can corrupt the picture")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::ui::d3d11 {

namespace {

// See the description of d3d11_feature_level. 11_1 is first, and is skipped for
// the 11_0 compatibility mode.
constexpr D3D_FEATURE_LEVEL kAllFeatureLevels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};

std::string WideToUtf8(const wchar_t* text) {
  int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) {
    return {};
  }
  std::string result(size_t(size - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
  return result;
}

}  // namespace

bool D3D11Provider::IsD3D11APIAvailable() {
  HMODULE library_d3d11 = LoadLibraryW(L"d3d11.dll");
  if (!library_d3d11) {
    return false;
  }
  bool available = GetProcAddress(library_d3d11, "D3D11CreateDevice") != nullptr;
  FreeLibrary(library_d3d11);
  return available;
}

void D3D11Provider::LogDebugMessages() {
  if (!info_queue_) {
    return;
  }
  constexpr uint32_t kMaxCountPerMessage = 5;
  UINT64 message_count = info_queue_->GetNumStoredMessagesAllowedByRetrievalFilter();
  std::vector<uint8_t> buffer;
  for (UINT64 i = 0; i < message_count; ++i) {
    SIZE_T size = 0;
    if (FAILED(info_queue_->GetMessage(i, nullptr, &size)) || !size) {
      continue;
    }
    buffer.resize(size);
    auto* message = reinterpret_cast<D3D11_MESSAGE*>(buffer.data());
    if (FAILED(info_queue_->GetMessage(i, message, &size)) ||
        ++debug_message_counts_[uint32_t(message->ID)] > kMaxCountPerMessage) {
      continue;
    }
    std::string_view description(message->pDescription);
    if (message->Severity <= D3D11_MESSAGE_SEVERITY_ERROR) {
      REXLOG_ERROR("Direct3D 11 debug layer: {}", description);
    } else {
      REXLOG_WARN("Direct3D 11 debug layer: {}", description);
    }
  }
  if (message_count) {
    info_queue_->ClearStoredMessages();
  }
}

std::unique_ptr<D3D11Provider> D3D11Provider::Create() {
  std::unique_ptr<D3D11Provider> provider(new D3D11Provider);
  if (!provider->Initialize()) {
    rex::FatalError(
        "Unable to initialize Direct3D 11 graphics subsystem.\n"
        "\n"
        "Ensure that you have the latest drivers for your GPU and it supports "
        "Direct3D 11 with the feature level 11_0.");
    return nullptr;
  }
  return provider;
}

D3D11Provider::~D3D11Provider() {
  present_context_state_.Reset();
  immediate_context_1_.Reset();
  info_queue_.Reset();
  if (immediate_context_ != nullptr) {
    // Not ClearState: nothing else may be using the context at this point, but
    // the owner of its state (the command processor) is responsible for it.
    immediate_context_->Flush();
  }
  if (multithread_ != nullptr) {
    multithread_->Release();
  }
  if (immediate_context_ != nullptr) {
    immediate_context_->Release();
  }
  if (device_ != nullptr) {
    if (debug_layer_enabled_) {
      Microsoft::WRL::ComPtr<ID3D11Debug> d3d11_debug;
      if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&d3d11_debug)))) {
        d3d11_debug->ReportLiveDeviceObjects(D3D11_RLDO_DETAIL);
      }
    }
    device_->Release();
  }
  if (adapter_ != nullptr) {
    adapter_->Release();
  }
  if (dxgi_factory2_ != nullptr) {
    dxgi_factory2_->Release();
  }
  if (dxgi_factory_ != nullptr) {
    dxgi_factory_->Release();
  }

  if (debug_layer_enabled_ && pfn_dxgi_get_debug_interface1_) {
    Microsoft::WRL::ComPtr<IDXGIDebug> dxgi_debug;
    if (SUCCEEDED(pfn_dxgi_get_debug_interface1_(0, IID_PPV_ARGS(&dxgi_debug)))) {
      dxgi_debug->ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_ALL);
    }
  }

  if (library_d3d11_ != nullptr) {
    FreeLibrary(library_d3d11_);
  }
  if (library_dxgi_ != nullptr) {
    FreeLibrary(library_dxgi_);
  }
}

bool D3D11Provider::Initialize() {
  // Load the core libraries.
  library_dxgi_ = LoadLibraryW(L"dxgi.dll");
  library_d3d11_ = LoadLibraryW(L"d3d11.dll");
  if (!library_dxgi_ || !library_d3d11_) {
    REXLOG_ERROR("Failed to load dxgi.dll or d3d11.dll");
    return false;
  }
  pfn_create_dxgi_factory1_ =
      PFNCreateDXGIFactory1(GetProcAddress(library_dxgi_, "CreateDXGIFactory1"));
  pfn_dxgi_get_debug_interface1_ =
      PFNDXGIGetDebugInterface1(GetProcAddress(library_dxgi_, "DXGIGetDebugInterface1"));
  pfn_d3d11_create_device_ =
      PFN_D3D11_CREATE_DEVICE(GetProcAddress(library_d3d11_, "D3D11CreateDevice"));
  if (!pfn_create_dxgi_factory1_ || !pfn_d3d11_create_device_) {
    REXLOG_ERROR("Failed to get CreateDXGIFactory1 or D3D11CreateDevice");
    return false;
  }

  // The DXGI factory. Not a debug factory: CreateDXGIFactory2 isn't on every
  // supported OS, and the D3D11 debug layer covers DXGI misuse it reports.
  IDXGIFactory1* dxgi_factory;
  if (FAILED(pfn_create_dxgi_factory1_(IID_PPV_ARGS(&dxgi_factory)))) {
    REXLOG_ERROR("Failed to create a DXGI 1.1 factory");
    return false;
  }
  dxgi_factory_ = dxgi_factory;
  if (FAILED(dxgi_factory_->QueryInterface(IID_PPV_ARGS(&dxgi_factory2_)))) {
    dxgi_factory2_ = nullptr;
  }

  // Probe FL11_0 on every candidate. Optional features must not affect
  // selection, nor reject old D3D11 runtimes that don't recognize FL11_1.
  auto adapter_supports_11_0 = [this](IDXGIAdapter1* adapter) {
    return SUCCEEDED(pfn_d3d11_create_device_(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                              kAllFeatureLevels + 1, 1,
                                              D3D11_SDK_VERSION, nullptr, nullptr, nullptr));
  };

  // Choose the adapter like the Direct3D 12 provider. Without a forced one,
  // the high-performance GPU first: EnumAdapters1 lists a laptop's integrated
  // GPU first.
  std::vector<Microsoft::WRL::ComPtr<IDXGIAdapter1>> adapters;
  std::vector<AdapterCandidate> candidates;
  std::vector<LUID> adapter_luids;
  std::string adapter_names;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> enumerated_adapter;
  for (UINT i = 0; dxgi_factory_->EnumAdapters1(i, enumerated_adapter.ReleaseAndGetAddressOf()) == S_OK;
       ++i) {
    DXGI_ADAPTER_DESC1 candidate_desc = {};
    enumerated_adapter->GetDesc1(&candidate_desc);
    candidates.push_back({WideToUtf8(candidate_desc.Description),
                          (candidate_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0});
    adapter_names += (adapter_names.empty() ? "" : ", ") + candidates.back().name;
    adapter_luids.push_back(candidate_desc.AdapterLuid);
    adapters.push_back(enumerated_adapter);
  }
  std::vector<size_t> high_performance_order;
  Microsoft::WRL::ComPtr<IDXGIFactory6> dxgi_factory6;
  if (SUCCEEDED(dxgi_factory_->QueryInterface(IID_PPV_ARGS(&dxgi_factory6)))) {
    for (UINT i = 0;
         dxgi_factory6->EnumAdapterByGpuPreference(
             i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
             IID_PPV_ARGS(enumerated_adapter.ReleaseAndGetAddressOf())) == S_OK;
         ++i) {
      DXGI_ADAPTER_DESC1 preferred_desc;
      if (FAILED(enumerated_adapter->GetDesc1(&preferred_desc))) {
        continue;
      }
      for (size_t j = 0; j < adapter_luids.size(); ++j) {
        if (adapter_luids[j].LowPart == preferred_desc.AdapterLuid.LowPart &&
            adapter_luids[j].HighPart == preferred_desc.AdapterLuid.HighPart) {
          high_performance_order.push_back(j);
          break;
        }
      }
    }
  }
  const std::string adapter_name_part = REXCVAR_GET(d3d11_adapter_name);
  const int32_t adapter_cvar = REXCVAR_GET(d3d11_adapter);
  const std::optional<size_t> adapter_index =
      SelectAdapter(candidates, high_performance_order, adapter_name_part, adapter_cvar,
                    [&](size_t i) { return adapter_supports_11_0(adapters[i].Get()); });
  if (!adapter_index) {
    REXLOG_ERROR(
        "Failed to get an adapter supporting Direct3D 11 with the feature level 11_0 "
        "(d3d11_adapter_name \"{}\", d3d11_adapter {}). Not using another one instead. Found: {}",
        adapter_name_part, adapter_cvar, adapter_names);
    return false;
  }
  IDXGIAdapter1* adapter = adapters[*adapter_index].Detach();
  adapter_ = adapter;
  DXGI_ADAPTER_DESC1 adapter_desc;
  if (FAILED(adapter_->GetDesc1(&adapter_desc))) {
    REXLOG_ERROR("Failed to get the DXGI adapter description");
    return false;
  }
  adapter_vendor_id_ = GpuVendorID(adapter_desc.VendorId);
  adapter_device_id_ = adapter_desc.DeviceId;
  adapter_name_ = WideToUtf8(adapter_desc.Description);
  adapter_dedicated_video_memory_ = adapter_desc.DedicatedVideoMemory;
  adapter_is_software_ = (adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
  hardware_profile_ = SelectHardwareProfile(REXCVAR_GET(d3d11_hardware_profile),
                                             adapter_desc.VendorId, adapter_desc.DeviceId,
                                             adapter_is_software_);
  feature_level_11_0_compatibility_ =
      !UseModernFeatures(REXCVAR_GET(d3d11_feature_level), hardware_profile_);
  const D3D_FEATURE_LEVEL* feature_levels =
      kAllFeatureLevels + (feature_level_11_0_compatibility_ ? 1 : 0);
  UINT feature_level_count = feature_level_11_0_compatibility_ ? 1 : 2;
  REXGPU_INFO("Direct3D 11 hardware profile: {} (requested {})",
              HardwareProfileName(hardware_profile_), REXCVAR_GET(d3d11_hardware_profile));

  LARGE_INTEGER driver_version;
  if (SUCCEEDED(adapter_->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver_version))) {
    adapter_driver_version_ = fmt::format(
        "{}.{}.{}.{}", uint32_t(driver_version.QuadPart >> 48) & 0xFFFF,
        uint32_t(driver_version.QuadPart >> 32) & 0xFFFF,
        uint32_t(driver_version.QuadPart >> 16) & 0xFFFF, uint32_t(driver_version.QuadPart) & 0xFFFF);
  }
  REXGPU_INFO("DXGI adapter: {} (vendor 0x{:04X}, device 0x{:04X})",
              WideToUtf8(adapter_desc.Description), adapter_desc.VendorId,
              adapter_desc.DeviceId);

  // Create the device. BGRA support for the B8G8R8A8 swap chain and UI.
  UINT create_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  bool debug = REXCVAR_GET(d3d11_debug);
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* immediate_context = nullptr;
  D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL(0);
  HRESULT create_result = E_FAIL;
  auto create_device = [&](UINT flags) {
    HRESULT result = pfn_d3d11_create_device_(
        adapter_, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
        feature_levels, feature_level_count, D3D11_SDK_VERSION,
        &device, &feature_level, &immediate_context);
    if (result == E_INVALIDARG && feature_level_count == 2) {
      // Windows 7's original runtime doesn't recognize 11_1. Preserve
      // explicit adapter selection and retry with the legacy feature level.
      if (immediate_context) { immediate_context->Release(); immediate_context = nullptr; }
      if (device) { device->Release(); device = nullptr; }
      feature_levels = kAllFeatureLevels + 1;
      feature_level_count = 1;
      feature_level_11_0_compatibility_ = true;
      result = pfn_d3d11_create_device_(
          adapter_, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
          feature_levels, feature_level_count, D3D11_SDK_VERSION,
          &device, &feature_level, &immediate_context);
    }
    return result;
  };
  if (debug) {
    create_result = create_device(create_flags | D3D11_CREATE_DEVICE_DEBUG);
    if (FAILED(create_result)) {
      // DXGI_ERROR_SDK_COMPONENT_MISSING if the SDK layers aren't installed.
      REXLOG_WARN(
          "Failed to create the Direct3D 11 device with the debug layer (HRESULT 0x{:08X}), "
          "creating it without",
          static_cast<unsigned>(create_result));
      debug = false;
    }
  }
  if (!debug) {
    create_result = create_device(create_flags);
  }
  if (FAILED(create_result) || !device || !immediate_context) {
    REXLOG_ERROR("Failed to create a Direct3D 11 feature level 11_0 device (HRESULT 0x{:08X})",
                 static_cast<unsigned>(create_result));
    if (immediate_context) {
      immediate_context->Release();
    }
    if (device) {
      device->Release();
    }
    return false;
  }
  device_ = device;
  immediate_context_ = immediate_context;
  feature_level_ = feature_level;
  debug_layer_enabled_ = debug;

  // The immediate context is shared by the command processor thread and the
  // presenter (which only executes command lists and presents on it): make
  // each call atomic. See the threading contract in d3d11_provider.h.
  if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&multithread_)))) {
    REXLOG_ERROR("Failed to get ID3D10Multithread from the Direct3D 11 device");
    return false;
  }
  multithread_->SetMultithreadProtected(TRUE);

  // Before anything is bound. See GetPresentContextState.
  const bool use_shared_for_rtss = REXCVAR_GET(d3d11_present_rtss_auto) &&
      GetModuleHandleW(L"RTSSHooks64.dll") != nullptr;
  if (use_shared_for_rtss) REXLOG_INFO("Direct3D 11: RTSS detected, using shared presentation state");
  if (REXCVAR_GET(d3d11_present_separate_state) && !use_shared_for_rtss) {
    Microsoft::WRL::ComPtr<ID3D11Device1> device_1;
    Microsoft::WRL::ComPtr<ID3DDeviceContextState> own_state;
    if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&device_1))) &&
        SUCCEEDED(immediate_context_->QueryInterface(IID_PPV_ARGS(&immediate_context_1_))) &&
        SUCCEEDED(device_1->CreateDeviceContextState(0, &feature_level_, 1, D3D11_SDK_VERSION,
                                                     __uuidof(ID3D11Device1), nullptr,
                                                     &own_state))) {
      immediate_context_1_->SwapDeviceContextState(own_state.Get(), &present_context_state_);
    }
    if (!present_context_state_) {
      REXLOG_INFO("Direct3D 11: no separate context state for presenting");
    }
  }

  if (debug_layer_enabled_) {
    if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&info_queue_)))) {
      D3D11_MESSAGE_SEVERITY denied_severities[] = {
          D3D11_MESSAGE_SEVERITY_INFO,
      };
      D3D11_INFO_QUEUE_FILTER filter = {};
      filter.DenyList.NumSeverities = UINT(rex::countof(denied_severities));
      filter.DenyList.pSeverityList = denied_severities;
      // Usual on the Xbox 360: a pixel shader writing a color while only depth is drawn. The
      // behavior is defined, the message itself says so.
      D3D11_MESSAGE_ID denied_ids[] = {D3D11_MESSAGE_ID_DEVICE_DRAW_RENDERTARGETVIEW_NOT_SET};
      filter.DenyList.NumIDs = UINT(rex::countof(denied_ids));
      filter.DenyList.pIDList = denied_ids;
      info_queue_->PushStorageFilter(&filter);
    }
  }

  // Device features.
  D3D11_FEATURE_DATA_THREADING threading = {};
  if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_THREADING, &threading,
                                             sizeof(threading)))) {
    driver_command_lists_ = threading.DriverCommandLists != FALSE;
    driver_concurrent_creates_ = threading.DriverConcurrentCreates != FALSE;
  }

  // Optional features, never used in the 11_0 compatibility mode.
  ps_specified_stencil_reference_supported_ = false;
  if (!feature_level_11_0_compatibility_) {
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options2 = {};
    if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options2,
                                               sizeof(options2)))) {
      ps_specified_stencil_reference_supported_ =
          options2.PSSpecifiedStencilRefSupported != FALSE;
    }
  }

  // The guest output and the presenter's intermediate textures are
  // R10G10B10A2_UNORM render targets sampled by the presenter; FL 11_0
  // requires both, but fail loudly rather than black-screen on a bad driver.
  UINT guest_output_format_support = 0;
  device_->CheckFormatSupport(DXGI_FORMAT_R10G10B10A2_UNORM, &guest_output_format_support);
  constexpr UINT kGuestOutputRequiredSupport = D3D11_FORMAT_SUPPORT_TEXTURE2D |
                                               D3D11_FORMAT_SUPPORT_RENDER_TARGET |
                                               D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
  if ((guest_output_format_support & kGuestOutputRequiredSupport) != kGuestOutputRequiredSupport) {
    REXLOG_ERROR(
        "The Direct3D 11 device doesn't support DXGI_FORMAT_R10G10B10A2_UNORM render targets "
        "with sampling (support 0x{:08X})",
        guest_output_format_support);
    return false;
  }
  guest_output_uav_store_supported_ = false;
  if (guest_output_format_support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) {
    D3D11_FEATURE_DATA_FORMAT_SUPPORT2 format_support2 = {};
    format_support2.InFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
    if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &format_support2,
                                               sizeof(format_support2)))) {
      guest_output_uav_store_supported_ =
          (format_support2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
    }
  }

  REXGPU_INFO(
      "Direct3D 11 device:\n"
      "* Feature level: {}_{}{}\n"
      "* Driver: {}\n"
      "* Dedicated video memory: {} MB\n"
      "* Stencil reference output from pixel shaders: {}\n"
      "* Debug layer: {}\n"
      "* Driver command lists: {}\n"
      "* Driver concurrent creates: {}\n"
      "* R10G10B10A2_UNORM typed UAV store: {}\n"
      "* DXGI 1.2 factory: {}",
      (uint32_t(feature_level_) >> 12) & 0xF, (uint32_t(feature_level_) >> 8) & 0xF,
      feature_level_11_0_compatibility_ ? " (compatibility mode, no optional features used)" : "",
      adapter_driver_version_.empty() ? "unknown" : adapter_driver_version_,
      adapter_dedicated_video_memory_ >> 20,
      ps_specified_stencil_reference_supported_ ? "yes" : "no",
      debug_layer_enabled_ ? "yes" : "no", driver_command_lists_ ? "yes" : "no (emulated)",
      driver_concurrent_creates_ ? "yes" : "no", guest_output_uav_store_supported_ ? "yes" : "no",
      dxgi_factory2_ ? "yes" : "no");

  return true;
}

std::unique_ptr<Presenter> D3D11Provider::CreatePresenter(
    Presenter::HostGpuLossCallback host_gpu_loss_callback) {
  return D3D11Presenter::Create(host_gpu_loss_callback, *this);
}

std::unique_ptr<ImmediateDrawer> D3D11Provider::CreateImmediateDrawer() {
  return D3D11ImmediateDrawer::Create(*this);
}

}  // namespace rex::ui::d3d11
