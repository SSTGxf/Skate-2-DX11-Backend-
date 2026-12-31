// Copyright: see LICENSE. BSD 3-Clause License.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace rex::ui::d3d11 {

enum class HardwareProfile { kOff, kGF110, kRDNA2, kRDNA1 };

// PCI device IDs, not marketing names. Unknown devices deliberately stay on
// the existing path (including RDNA1, other Fermi dies, APUs and WARP).
constexpr HardwareProfile DetectHardwareProfile(uint32_t vendor, uint32_t device,
                                                bool software) {
  if (software) return HardwareProfile::kOff;
  if (vendor == 0x10DE) {
    switch (device) {
      case 0x1080: case 0x1081: case 0x1082: case 0x1084:
      case 0x1086: case 0x1087: case 0x1088: case 0x1089:
      case 0x1091: case 0x1094:
        return HardwareProfile::kGF110;
    }
  }
  if (vendor == 0x1002) {
    switch (device) {
      // Navi 21, 22, 23, 24 discrete GPUs. Not an exhaustive device list.
      case 0x73A0: case 0x73A1: case 0x73A2: case 0x73A3:
      case 0x73AB: case 0x73AE: case 0x73AF: case 0x73BF:
      case 0x73C0: case 0x73C1: case 0x73C3: case 0x73C5: case 0x73DF:
      case 0x73E0: case 0x73E1: case 0x73E3: case 0x73EF: case 0x73FF:
      case 0x7420: case 0x7421: case 0x7422: case 0x7423: case 0x743F:
        return HardwareProfile::kRDNA2;
    }
  }
  return HardwareProfile::kOff;
}

constexpr HardwareProfile SelectHardwareProfile(std::string_view requested, uint32_t vendor,
                                                uint32_t device, bool software) {
  if (requested == "gf110") return HardwareProfile::kGF110;
  if (requested == "rdna1") return HardwareProfile::kRDNA1;
  if (requested == "residency-auto") {
    if (!software && vendor == 0x1002) {
      switch (device) {
        case 0x7310: case 0x7312: case 0x7318: case 0x7319: case 0x731A:
        case 0x731B: case 0x731E: case 0x731F: case 0x7340: case 0x7341:
        case 0x7347: case 0x734F: case 0x7360: return HardwareProfile::kRDNA1;
      }
    }
    return DetectHardwareProfile(vendor, device, software);
  }
  if (requested == "rdna2") return HardwareProfile::kRDNA2;
  if (requested == "auto") return DetectHardwareProfile(vendor, device, software);
  return HardwareProfile::kOff;
}

constexpr std::string_view HardwareProfileName(HardwareProfile profile) {
  switch (profile) {
    case HardwareProfile::kGF110: return "gf110";
    case HardwareProfile::kRDNA2: return "rdna2";
    case HardwareProfile::kRDNA1: return "rdna1";
    default: return "off";
  }
}

constexpr bool UseModernFeatures(std::string_view feature_level, HardwareProfile profile) {
  return feature_level == "max" ||
         (feature_level == "profile" && (profile == HardwareProfile::kRDNA2 || profile == HardwareProfile::kRDNA1));
}

// Keep uploads bounded on PCIe 2.0. On RDNA2, batching small transfers from
// the start can reduce page protection and driver overhead in loading spikes.
constexpr uint32_t ReadAheadBlockBytes(HardwareProfile profile) {
  return profile == HardwareProfile::kGF110 ? (1u << 16) : (1u << 18);
}
constexpr uint64_t ReadAheadThresholdBytes(HardwareProfile profile) {
  return (profile == HardwareProfile::kRDNA2 || profile == HardwareProfile::kRDNA1) ? 0 : (1u << 20);
}

// Larger bounded reads only during upload-heavy frames. Avoid extra allocation
// on GF110; the guest mirror stays the destination. No staging buffers are added.
constexpr uint32_t AdaptiveReadAheadBlockBytes(HardwareProfile profile, uint64_t frame_bytes) {
  if (profile == HardwareProfile::kGF110) {
    return frame_bytes >= (8u << 20) ? (256u << 10) :
           frame_bytes >= (1u << 20) ? (128u << 10) : ReadAheadBlockBytes(profile);
  }
  if (profile == HardwareProfile::kRDNA2 && frame_bytes >= (8u << 20)) return 512u << 10;
  return ReadAheadBlockBytes(profile);
}

// Never silently reinterpret an explicit budget. A zero DXGI budget is
// treated as unavailable, as is a zero/small dedicated-memory size (iGPU).
constexpr uint64_t EffectiveMemoryBudget(uint64_t explicit_budget, uint64_t dedicated,
                                         uint64_t dxgi_budget, bool budget_aware) {
  if (explicit_budget) return explicit_budget;
  if (budget_aware && dedicated >= (uint64_t(1) << 30) && dxgi_budget) {
    return std::min(dedicated, dxgi_budget);
  }
  return dedicated;
}

// Conservative pressure threshold without multiplying potentially large sizes.
constexpr bool IsMemoryPressure(uint64_t used, uint64_t budget) {
  return budget && used >= budget - budget / 10;
}

// Hysteresis prevents repeated trimming at the threshold.
constexpr bool ResidencyPressure(bool previous, uint64_t used, uint64_t budget) {
  return budget && used >= budget - budget / (previous ? 5 : 10);
}
// Account for untracked driver allocations, without unsigned underflow.
constexpr uint64_t ResidencyTextureBudget(uint64_t budget, uint64_t fixed,
                                          uint64_t estimated, uint64_t actual,
                                          bool pressure) {
  const uint64_t overhead = actual > estimated ? actual - estimated : 0;
  const uint64_t target = budget - budget / (pressure ? 5 : 10);
  const uint64_t left = target > fixed ? target - fixed : 0;
  return left > overhead ? left - overhead : 0;
}
}  // namespace rex::ui::d3d11
