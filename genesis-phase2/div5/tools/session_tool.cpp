// Division V Session tool (Genesis Phase II). Runs the synthetic
// host/client lifecycle (Hello/Auth/Active/Ping/Bye plus early-State,
// replay, tamper, and expiry cases) in-process. No sockets, no real
// clients. All output is SYNTHETIC evidence.
#include <cstdio>

#include "div5/session_lifecycle.hpp"

int main() {
    auto r = div5::session_lifecycle::run_synthetic_lifecycle();
    std::printf("Project Session lifecycle [SYNTHETIC host/client]\n");
    std::printf("host final: %s  client final: %s  expired client: %s\n",
                div5::session_lifecycle::phase_name(r.host_final),
                div5::session_lifecycle::phase_name(r.client_final),
                div5::session_lifecycle::phase_name(r.expired_client_final));
    std::printf("state_before_auth_rejected=%llu replay_rejected=%llu "
                "tamper_rejected=%llu pings_answered=%llu\n",
                (unsigned long long)r.state_before_auth_rejected,
                (unsigned long long)r.replay_rejected,
                (unsigned long long)r.tamper_rejected,
                (unsigned long long)r.pings_answered);
    std::printf("host transitions:\n");
    for (const auto& t : r.host_transitions) std::printf("  %s\n", t.c_str());
    std::printf("client transitions:\n");
    for (const auto& t : r.client_transitions)
        std::printf("  %s\n", t.c_str());
    bool ok = r.host_final == div5::session_lifecycle::Phase::Closed &&
              r.client_final == div5::session_lifecycle::Phase::Closed &&
              r.expired_client_final ==
                  div5::session_lifecycle::Phase::Expired &&
              r.state_before_auth_rejected == 1 && r.replay_rejected == 1 &&
              r.tamper_rejected == 1 && r.pings_answered == 1;
    std::printf("lifecycle verdict: %s [SYNTHETIC]\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
