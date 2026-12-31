// Portable policy tests, also run on Linux without an SDK or GPU.
#include <rex/graphics/d3d11/optimizations.h>
#include <rex/graphics/d3d11/edram_residency.h>
#include <array>
#include <random>
#include <rex/ui/d3d11/hardware_profile.h>

#include <cstdlib>
#include <iostream>
#include <string>

using namespace rex::ui::d3d11;
using rex::graphics::d3d11::Optimizations;
using rex::graphics::d3d11::EdramResidency;
using P = HardwareProfile;

static int checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::cerr << __LINE__ << ": " #condition "\n"; return EXIT_FAILURE; } } while (false)

int main() {
  CHECK(SelectHardwareProfile("residency-auto", 0x1002, 0x731f, false) == P::kRDNA1);
  CHECK(SelectHardwareProfile("residency-auto", 0x1002, 0x731f, true) == P::kOff);
  CHECK(UseModernFeatures("profile", P::kRDNA1));
  for (auto profile : {P::kGF110, P::kRDNA1, P::kRDNA2}) {
    auto opt = Optimizations::Parse("residency", nullptr, profile);
    CHECK(opt.residencybudget && opt.stagedupload && opt.lifetimeaudit && opt.selectiveresident);
    CHECK(Optimizations::Parse(opt.ToString()).ToString() == opt.ToString());
    CHECK(!Optimizations::Parse("overdrive", nullptr, profile).stagedupload);
    CHECK(Optimizations::Parse("residency,-residency", nullptr, profile).ToString() == "none");
  }
  CHECK(ResidencyPressure(false, 90, 100));
  CHECK(!ResidencyPressure(false, 89, 100));
  CHECK(ResidencyPressure(true, 85, 100));
  CHECK(!ResidencyPressure(true, 79, 100));
  CHECK(ResidencyTextureBudget(1000, 600, 800, 850, false) == 250);
  CHECK(ResidencyTextureBudget(1000, 900, 950, 1000, true) == 0);
  CHECK(ResidencyTextureBudget(0, 1000, 0, UINT64_MAX, true) == 0);
  EdramResidency selective;
  int aa = 0, bb = 0;
  selective.Mark(0, 4, 2, 1, &aa, false);
  selective.Mark(2, 4, 2, 1, &bb, false);
  selective.ForgetSource(&aa);
  CHECK(!selective.Matches(0, &aa, false));
  CHECK(selective.Matches(2, &bb, false));
  CHECK(DetectHardwareProfile(0x10de, 0x1081, false) == P::kGF110);
  CHECK(DetectHardwareProfile(0x10de, 0x1080, false) == P::kGF110);
  CHECK(DetectHardwareProfile(0x10de, 0x1c02, false) == P::kOff);
  for (auto id : {0x73bf, 0x73df, 0x73ff, 0x743f})
    CHECK(DetectHardwareProfile(0x1002, id, false) == P::kRDNA2);
  CHECK(DetectHardwareProfile(0x1002, 0x731f, false) == P::kOff); // Navi 10
  CHECK(DetectHardwareProfile(0x1002, 0x744c, false) == P::kOff); // Navi 31
  CHECK(DetectHardwareProfile(0x1002, 0x1681, false) == P::kOff); // APU
  CHECK(DetectHardwareProfile(0x1002, 0x73bf, true) == P::kOff);
  CHECK(DetectHardwareProfile(0x1234, 0x1081, false) == P::kOff);
  CHECK(SelectHardwareProfile("off", 0x10de, 0x1081, false) == P::kOff);
  CHECK(SelectHardwareProfile("auto", 0x10de, 0x1081, false) == P::kGF110);
  CHECK(SelectHardwareProfile("rdna2", 0, 0, true) == P::kRDNA2); // forced WARP test
  CHECK(SelectHardwareProfile("gf110", 0, 0, true) == P::kGF110);
  CHECK(UseModernFeatures("profile", P::kRDNA2));
  CHECK(!UseModernFeatures("profile", P::kGF110));
  CHECK(!UseModernFeatures("profile", P::kOff));
  CHECK(!UseModernFeatures("11_0", P::kRDNA2));
  CHECK(UseModernFeatures("max", P::kOff));
  CHECK(HardwareProfileName(P::kRDNA2) == "rdna2");
  CHECK(Optimizations::Parse("profile").ToString() == "none");
  CHECK(Optimizations::Parse("none", nullptr, P::kRDNA2).ToString() == "none");
  const auto all = Optimizations::Parse("all");
  CHECK(all.ToString() == "clear,overwrite,lazy,stencil,known,batching,extent,resolve,shaders,memory,direct,readahead,cbuffers,prewarm,repeat");
  CHECK(!all.transfercache && !all.budgetaware && !all.trimtargets && !all.queryflush);
  const auto fermi = Optimizations::Parse("profile", nullptr, P::kGF110);
  CHECK(fermi.transfercache && fermi.budgetaware && fermi.trimtargets && fermi.queryflush);
  CHECK(fermi.shaders && fermi.stencil && fermi.readahead && fermi.direct);
  const auto rdna = Optimizations::Parse("profile", nullptr, P::kRDNA2);
  CHECK(rdna.transfercache && rdna.budgetaware && !rdna.trimtargets && rdna.queryflush);
  CHECK(rdna.cbuffers && rdna.prewarm && rdna.readahead);
  CHECK(Optimizations::Parse(rdna.ToString()).ToString() == rdna.ToString());
  CHECK(Optimizations::Parse(fermi.ToString()).ToString() == fermi.ToString());
  CHECK(!Optimizations::Parse("profile,-transfercache", nullptr, P::kGF110).transfercache);
  CHECK(!Optimizations::Parse("profile,-readahead", nullptr, P::kRDNA2).readahead);
  CHECK(Optimizations::Parse("profile,none", nullptr, P::kGF110).ToString() == "none");
  CHECK(Optimizations::Parse("profile,-profile", nullptr, P::kGF110).ToString() == "none");
  CHECK(Optimizations::Parse("profile,-profile", nullptr, P::kRDNA2).ToString() == "none");
  CHECK(Optimizations::Parse("all,budgetaware").budgetaware);
  std::string unknown;
  Optimizations::Parse("profile,misspelled", &unknown, P::kGF110);
  CHECK(unknown == "misspelled");
  constexpr uint64_t MB = 1ull << 20;
  CHECK(EffectiveMemoryBudget(1280*MB, 8192*MB, 1024*MB, true) == 1280*MB);
  CHECK(EffectiveMemoryBudget(0, 1280*MB, 1000*MB, true) == 1000*MB);
  CHECK(EffectiveMemoryBudget(0, 1280*MB, 2000*MB, true) == 1280*MB);
  CHECK(EffectiveMemoryBudget(0, 1280*MB, 0, true) == 1280*MB);
  CHECK(EffectiveMemoryBudget(0, 1280*MB, 1000*MB, false) == 1280*MB);
  CHECK(EffectiveMemoryBudget(0, 128*MB, 8192*MB, true) == 128*MB);
  CHECK(!IsMemoryPressure(0, 0));
  CHECK(!IsMemoryPressure(899*MB, 1000*MB));
  CHECK(IsMemoryPressure(900*MB, 1000*MB));
  CHECK(IsMemoryPressure(1100*MB, 1000*MB));
  CHECK(ReadAheadBlockBytes(P::kGF110) == 65536);
  CHECK(ReadAheadBlockBytes(P::kRDNA2) == 262144);
  CHECK(ReadAheadThresholdBytes(P::kRDNA2) == 0);
  CHECK(ReadAheadThresholdBytes(P::kGF110) == 1048576);
  CHECK(ReadAheadThresholdBytes(P::kOff) == 1048576);
  CHECK(!all.resident && !all.resolveconstants && !all.adaptiveupload);
  CHECK(!fermi.resident && !rdna.resident);
  CHECK(Optimizations::Parse("overdrive").ToString() == "none");
  for (auto profile : {P::kGF110, P::kRDNA2}) {
    const auto overdrive = Optimizations::Parse("overdrive", nullptr, profile);
    CHECK(overdrive.resident && overdrive.resolveconstants && overdrive.adaptiveupload);
    CHECK(Optimizations::Parse(overdrive.ToString()).ToString() == overdrive.ToString());
    CHECK(Optimizations::Parse("overdrive,-resident,-resolveconstants,-adaptiveupload", nullptr,
                              profile).ToString() == Optimizations::Parse("profile", nullptr, profile).ToString());
    CHECK(Optimizations::Parse("overdrive,-overdrive", nullptr, profile).ToString() == "none");
  }
  CHECK(AdaptiveReadAheadBlockBytes(P::kGF110, 0) == 65536);
  CHECK(AdaptiveReadAheadBlockBytes(P::kGF110, MB) == 131072);
  CHECK(AdaptiveReadAheadBlockBytes(P::kGF110, 8*MB) == 262144);
  CHECK(AdaptiveReadAheadBlockBytes(P::kRDNA2, 8*MB-1) == 262144);
  CHECK(AdaptiveReadAheadBlockBytes(P::kRDNA2, 8*MB) == 524288);
  CHECK(AdaptiveReadAheadBlockBytes(P::kOff, 8*MB) == 262144);

  // Model the resident GPU buffer's metadata, including wrapping, different
  // source identities, swapped depth columns and conservative partial writes.
  EdramResidency resident;
  int a = 0, b = 0;
  CHECK(resident.Empty());
  resident.Mark(2046, 8, 4, 2, &a, false);
  CHECK(resident.Matches(0, &a, false));
  CHECK(!resident.Matches(0, &b, false));
  CHECK(!resident.Matches(0, &a, true));
  CHECK(resident.DirtyBounds(2046, 8, 4, 2, &a, false).Empty());
  resident.Invalidate(2047, 2);
  auto dirty = resident.DirtyBounds(2046, 8, 4, 2, &a, false);
  CHECK(dirty.x == 1 && dirty.y == 0 && dirty.width == 2 && dirty.height == 1);
  resident.Reset();
  resident.Mark(2046, 8, 8, 4, &a, false);
  resident.InvalidatePixels(2046, 8, 80, 16, 80, 16, 160, 32);
  dirty = resident.DirtyBounds(2046, 8, 8, 4, &a, false);
  CHECK(dirty.x == 1 && dirty.y == 1 && dirty.width == 1 && dirty.height == 1);
  resident.Reset();
  struct Sample { const void* source = nullptr; bool swapped = false; };
  std::array<Sample, EdramResidency::kTileCount> model{};
  std::mt19937 random(570);
  constexpr uint32_t mask = EdramResidency::kTileCount - 1;
  for (uint32_t step = 0; step < 10000; ++step) {
    const uint32_t start = random() & mask;
    const uint32_t pitch = 1 + random() % 64;
    const uint32_t width = 1 + random() % pitch;
    const uint32_t height = 1 + random() % 16;
    const void* source = random() & 1 ? &a : &b;
    const bool swapped = (random() & 1) != 0;
    switch (random() % 6) {
      case 0: {
        uint32_t length = random() % 2200;
        resident.Invalidate(start, length);
        for (uint32_t i = 0; i < length; ++i) model[(start+i)&mask] = {};
        break;
      }
      case 1: {
        resident.InvalidatePixels(start, pitch, 40, 8, 0, 0, width*40, height*8);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) model[(start+y*pitch+x)&mask] = {};
        break;
      }
      case 2:
      case 3: {
        dirty = resident.DirtyBounds(start, pitch, width, height, source, swapped);
        // Every miss must be inside, and the resulting operation must cover
        // exactly the same values as an unconditional GPU dump would.
        for (uint32_t y = 0; y < height; ++y) {
          for (uint32_t x = 0; x < width; ++x) {
            const auto& old = model[(start+y*pitch+x)&mask];
            bool hit = old.source == source && old.swapped == swapped;
            CHECK(resident.Matches(start+y*pitch+x, source, swapped) == hit);
            CHECK(hit || (!dirty.Empty() && x >= dirty.x && x < dirty.x+dirty.width &&
                          y >= dirty.y && y < dirty.y+dirty.height));
          }
        }
        if (!dirty.Empty()) resident.Mark(start+dirty.y*pitch+dirty.x, pitch,
                                         dirty.width, dirty.height, source, swapped);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) model[(start+y*pitch+x)&mask] = {source, swapped};
        break;
      }
      case 4:
        if (!(step % 31)) { model = {}; resident.Reset(); }
        break;
      default:
        break;
    }
    for (uint32_t tile = 0; tile < EdramResidency::kTileCount; tile += 17) {
      const auto& expected = model[tile];
      CHECK(resident.Matches(tile, &a, false) == (expected.source == &a && !expected.swapped));
      CHECK(resident.Matches(tile, &b, true) == (expected.source == &b && expected.swapped));
    }
  }
  std::cout << "Passed " << checks << " hardware policy and EDRAM residency checks\n";
  return EXIT_SUCCESS;
}
