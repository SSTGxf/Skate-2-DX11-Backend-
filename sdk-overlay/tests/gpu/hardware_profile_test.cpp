// Portable policy tests, also run on Linux without an SDK or GPU.
#include <rex/graphics/d3d11/optimizations.h>
#include <rex/ui/d3d11/hardware_profile.h>

#include <cstdlib>
#include <iostream>
#include <string>

using namespace rex::ui::d3d11;
using rex::graphics::d3d11::Optimizations;
using P = HardwareProfile;

static int checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::cerr << __LINE__ << ": " #condition "\n"; return EXIT_FAILURE; } } while (false)

int main() {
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
  std::cout << "Passed " << checks << " hardware policy checks\n";
  return EXIT_SUCCESS;
}
