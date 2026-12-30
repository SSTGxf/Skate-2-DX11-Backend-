// SPDX-License-Identifier: MIT
#include <rex/ui/d3d11/output_frame_pacer.h>
#include <cstdlib>
#include <iostream>

using rex::ui::d3d11::OutputFramePacer;
using Time = OutputFramePacer::Time;
using namespace std::chrono_literals;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::cerr << "FAIL: " << description << '\n';
    std::exit(1);
  }
}

int main() {
  OutputFramePacer p;
  Check(p.Admit(0, 0ns) && p.Admit(0, 0ns), "unlimited admits all");
  Check(p.Admit(30, 0ns), "first frame is immediate");
  Check(!p.Admit(30, 10ms), "early frame rejected");
  Check(p.Admit(30, 35ms), "late frame accepted");
  Check(!p.Admit(30, 60ms), "early next frame rejected");
  Check(p.Admit(30, 67ms), "phase correction avoids drift");
  Check(p.Admit(30, 10s), "long pause accepts once");
  Check(!p.Admit(30, 10s), "no catch-up burst");
  Check(p.Admit(40, 10s), "rate change resets");
  Check(!p.Admit(40, 10s + 24ms), "40 FPS early");
  Check(p.Admit(40, 10s + 25ms), "40 FPS deadline");
  Check(p.Admit(60, 10s + 25ms), "60 FPS rate change");
  Check(p.Admit(0, 10s + 25ms), "disable cap immediately");
  Check(p.Admit(30, 0ns), "reenable after disable");
  Check(p.Admit(30, -1ns), "clock regression resets");
  p.Reset();
  Check(p.Admit(30, -1ns), "explicit reset");
  Check(p.Admit(241, 0ns) && p.Admit(-1, 0ns), "invalid rate fails open");

  // Ten seconds of 1 ms render opportunities: captures every requested
  // cadence within one frame without accumulating the 1 ms polling error.
  for (int fps : {1, 30, 40, 60, 73, 240}) {
    p.Reset();
    int accepted = 0;
    for (int ms = 0; ms < 10000; ++ms) {
      if (p.Admit(fps, std::chrono::milliseconds(ms))) ++accepted;
    }
    Check(std::abs(accepted - fps * 10) <= 1, "long-run rate and drift");
  }
  // Ideal 60-Hz source: cap to 30 without sleeping or producing synthetic frames.
  p.Reset();
  int accepted = 0;
  for (int i = 0; i < 600; ++i) {
    if (p.Admit(30, Time(int64_t(i) * 1000000000LL / 60))) ++accepted;
  }
  Check(accepted == 300, "60 Hz source to 30 Hz output");
  std::cout << "PASS: unlimited, presets/custom, drift, stalls, reset, invalid input, 60-to-30\n";
}
