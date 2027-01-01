// Division V synthetic demo: prints classified figures only.
// No Skate launch, no PC, no Discord client, no sockets.
#include <cstdio>

#include "div5/discord_presence.hpp"
#include "div5/edram.hpp"
#include "div5/pacing.hpp"
#include "div5/screen_state.hpp"
#include "div5/session_protocol.hpp"

int main() {
    using namespace div5;
    auto cls = pacing::classify_fps();
    std::printf("Division V Skate Ecosystem (Genesis 2027) - synthetic demo\n");
    std::printf("guest FPS target: %.3f [%s] - %s\n",
                cls.target_guest_fps.value,
                pacing::evidence_name(cls.target_guest_fps.evidence),
                cls.target_guest_fps.note.c_str());
    std::printf("pilot FPS: %.3f [%s] - %s\n", cls.historical_pilot.value,
                pacing::evidence_name(cls.historical_pilot.evidence),
                cls.historical_pilot.note.c_str());
    std::printf("physical FPS: NOT MEASURED (Skate launch stop stands)\n\n");

    edram::DirtyTileTracker tiles(1280, 720, 128, 128);
    tiles.mark_rect(0, 0, 1280, 360, 5);
    tiles.mark_rect(0, 360, 1280, 360, 1);
    auto plan = edram::plan_resolves(tiles, tiles.tile_bytes(4, 1),
                                     1024 * 1024);
    std::printf("EDRAM dirty tiles: %zu, planned %llu bytes in %zu batches, "
                "deferred %zu tiles [SYNTHETIC model]\n",
                tiles.dirty_count(),
                (unsigned long long)plan.bytes_planned, plan.batches.size(),
                plan.deferred.size());

    auto res = session::run_synthetic_session({});
    std::printf("Project Session synthetic clients: sent=%llu delivered=%llu "
                "lost=%llu auth_rejected=%llu samples=%llu "
                "mean_interp_error=%.4f m max=%.4f m [SYNTHETIC]\n",
                (unsigned long long)res.packets_sent,
                (unsigned long long)res.packets_delivered,
                (unsigned long long)res.packets_lost,
                (unsigned long long)res.packets_rejected_auth,
                (unsigned long long)res.samples, res.mean_error_m,
                res.max_error_m);

    auto presence = discord::parse_presence_payload(
        R"({"cmd":"SET_ACTIVITY","data":{"activity":{"type":0,"name":"Skate","details":"Free skate"}}})");
    std::printf("Discord presence parse: connection=%s activity=%s "
                "benchmark_evidence=%s [SYNTHETIC payload]\n",
                discord::connection_name(presence.connection),
                discord::activity_name(presence.activity.kind),
                discord::benchmark_evidence_from_presence(presence)
                    ? "yes"
                    : "no (presence never proves gameplay)");
    auto unknown = discord::parse_presence_payload(R"({"cmd":"FUTURE"})");
    std::printf("Unknown presence payload: connection=%s recognized=%s "
                "(unknown stays unknown)\n",
                discord::connection_name(unknown.connection),
                unknown.recognized ? "yes" : "no");
    return 0;
}
