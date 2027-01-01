// Genesis Phase II Division V synthetic tests: backend/overlay
// integration, 60/30/20 targets only, Session lifecycle host/client,
// Discord IPC unknown-stays-unknown. No game launch, no sockets, no
// Discord client. All numbers SYNTHETIC; targets are TARGET evidence.
#include <cstdio>
#include <string>

#include "div5/backend.hpp"
#include "div5/discord_ipc.hpp"
#include "div5/overlay.hpp"
#include "div5/session_lifecycle.hpp"
#include "div5/targets.hpp"

namespace {
int checks = 0;
int failures = 0;
void check(bool cond, const char* what) {
    ++checks;
    if (!cond) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

using div5::screen::ScreenState;

div5::screen::Observation obs(std::int64_t t, ScreenState s,
                              const char* highlight = "") {
    div5::screen::Observation o;
    o.t_ms = t;
    o.state = s;
    o.confidence = 0.97;
    o.source = div5::screen::EvidenceSource::AutomatedVision;
    o.process_alive = true;
    o.highlighted_item = highlight;
    return o;
}

div5::backend::FrameInput frame(std::int64_t t_ms, std::uint64_t present_ns,
                                ScreenState s, const char* hl = "") {
    div5::backend::FrameInput in;
    in.t_ms = t_ms;
    in.present_ns = present_ns;
    in.observation = obs(t_ms, s, hl);
    in.dirty_rects.push_back({0, 0, 1280, 720, 3});
    return in;
}
}  // namespace

int main() {
    using namespace div5;

    // --- Targets 60/30/20 only ---
    check(targets::is_allowed_target_fps(60), "60 allowed");
    check(targets::is_allowed_target_fps(30), "30 allowed");
    check(targets::is_allowed_target_fps(20), "20 allowed");
    check(!targets::is_allowed_target_fps(45), "45 rejected");
    check(!targets::is_allowed_target_fps(144), "144 rejected");
    check(!targets::is_allowed_target_fps(0), "0 rejected");
    check(!targets::parse_target_fps("59"), "parse 59 rejected");
    check(!targets::parse_target_fps("60fps"), "parse junk rejected");
    check(!targets::parse_target_fps(""), "parse empty rejected");
    check(targets::parse_target_fps("30").value_or(0) == 30, "parse 30");
    check(targets::interval_ns_for_target(60).value_or(0) == 16666666ull,
          "60 interval");
    check(targets::interval_ns_for_target(20).value_or(0) == 50000000ull,
          "20 interval");
    check(!targets::interval_ns_for_target(45), "45 interval absent");

    // --- Backend engine: invalid target, clean gated flow ---
    {
        backend::BackendConfig bad;
        bad.target_fps = 45;
        backend::BackendEngine engine(bad);
        check(!engine.valid(), "backend rejects 45 target");
        auto s = engine.step(frame(0, 0, ScreenState::PressStart));
        check(!s.valid, "invalid backend emits invalid overlay state");
    }
    for (int target : {60, 30, 20}) {
        backend::BackendConfig cfg;
        cfg.target_fps = target;
        backend::BackendEngine engine(cfg);
        check(engine.valid(), "backend valid for allowed target");
        std::uint64_t interval = *targets::interval_ns_for_target(target);
        auto s0 = engine.step(frame(0, 0, ScreenState::PressStart));
        check(s0.valid && s0.target_fps == target, "overlay carries target");
        check(s0.can_send_navigation_input, "navigation allowed at PressStart");
        check(!s0.can_send_skating_input, "no skating at PressStart");
        check(s0.edram_used_bytes > 0 &&
                  s0.edram_used_bytes <= s0.edram_capacity_bytes,
              "EDRAM residency within 10 MiB");
        check(s0.dirty_tiles > 0, "dirty tiles tracked");
        engine.step(frame(100, interval, ScreenState::MainMenu));
        engine.step(frame(200, 2 * interval,
                          ScreenState::ContinueCareerHighlighted,
                          "Continue Career"));
        engine.step(frame(300, 3 * interval, ScreenState::Loading));
        auto g1 = engine.step(frame(400, 4 * interval, ScreenState::Gameplay));
        check(!g1.can_start_benchmark_timing,
              "timing blocked before 3 gameplay confirmations");
        engine.step(frame(500, 5 * interval, ScreenState::Gameplay));
        auto in = frame(600, 6 * interval, ScreenState::Gameplay);
        in.attempt_skating_input = true;
        in.attempt_benchmark_timing = true;
        auto g3 = engine.step(in);
        check(g3.can_send_skating_input, "skating after confirmed gameplay");
        check(g3.can_start_benchmark_timing, "timing after confirmed gameplay");
        check(engine.violations().empty(), "clean flow has no violations");
        check(engine.benchmark_timing_valid(), "clean timing valid");
        check(g3.synthetic_measured_fps.has_value(),
              "synthetic measured FPS present from injected clock");
    }

    // --- Backend: menu violation and death stop ---
    {
        backend::BackendEngine engine(backend::BackendConfig{});
        engine.step(frame(0, 0, ScreenState::PressStart));
        auto in = frame(100, 16666666ull, ScreenState::MainMenu);
        in.attempt_skating_input = true;
        in.attempt_benchmark_timing = true;
        auto s = engine.step(in);
        check(s.violations.size() == 2, "menu skating+timing violations");
        check(!engine.benchmark_timing_valid(), "menu timing invalid");
    }
    {
        backend::BackendEngine engine(backend::BackendConfig{});
        engine.step(frame(0, 0, ScreenState::PressStart));
        auto dead_in = frame(100, 16666666ull, ScreenState::Exited);
        dead_in.observation->process_alive = false;
        dead_in.attempt_skating_input = true;
        auto s = engine.step(dead_in);
        check(s.process_dead && s.must_stop_inputs, "death stops inputs");
        check(!s.can_send_skating_input, "no skating after death");
        check(s.violations.size() == 1 &&
                  s.violations[0].find("input_after_death") == 0,
              "input_after_death named");
    }
    // EDRAM deferral: tiny resolve budget defers, never drops.
    {
        backend::BackendConfig cfg;
        cfg.resolve_budget_bytes = 1;
        backend::BackendEngine engine(cfg);
        auto s = engine.step(frame(0, 0, ScreenState::PressStart));
        check(s.deferred_tiles > 0, "over-budget tiles deferred");
        auto s2 = engine.step(frame(100, 16666666ull, ScreenState::MainMenu));
        check(s2.dirty_tiles >= s.deferred_tiles,
              "deferred tiles remain dirty next frame");
    }

    // --- Overlay JSON roundtrip + unknown stays unknown ---
    {
        backend::BackendEngine engine(backend::BackendConfig{});
        auto s = engine.step(frame(0, 0, ScreenState::PressStart));
        std::string json = overlay::to_json(s);
        check(json.find("\"target_evidence\":\"TARGET\"") !=
                  std::string::npos,
              "target labelled TARGET in JSON");
        auto back = overlay::from_json(json);
        check(back.valid && back.target_fps == 60, "JSON roundtrip target");
        check(back.screen_state == ScreenState::PressStart,
              "JSON roundtrip screen");
        check(back.edram_used_bytes == s.edram_used_bytes,
              "JSON roundtrip EDRAM");
        auto bad_target = overlay::from_json(
            "{\"valid\":true,\"target_fps\":45,\"screen_state\":\"Gameplay\"}");
        check(!bad_target.valid, "JSON target 45 invalid");
        check(bad_target.screen_state == ScreenState::Unknown,
              "invalid JSON screen stays Unknown");
        auto junk = overlay::from_json("not json");
        check(!junk.valid && junk.screen_state == ScreenState::Unknown,
              "malformed JSON stays Unknown");
        auto unknown_screen = overlay::from_json(
            "{\"valid\":true,\"target_fps\":30,\"screen_state\":\"FUTURE\"}");
        check(unknown_screen.screen_state == ScreenState::Unknown,
              "unknown screen name stays Unknown");
        std::string text = overlay::render_text_overlay(s, nullptr);
        check(text.find("TARGET, not a result") != std::string::npos,
              "overlay labels target");
        check(text.find("Discord connection Unknown") != std::string::npos,
              "overlay Discord unknown without feed");
    }

    // --- Session lifecycle synthetic host/client ---
    {
        auto r = session_lifecycle::run_synthetic_lifecycle();
        check(r.host_final == session_lifecycle::Phase::Closed,
              "host closes cleanly");
        check(r.client_final == session_lifecycle::Phase::Closed,
              "client closes cleanly");
        check(r.expired_client_final == session_lifecycle::Phase::Expired,
              "stalled handshake expires");
        check(r.state_before_auth_rejected == 1,
              "state before auth rejected once");
        check(r.replay_rejected == 1, "replay rejected once");
        check(r.tamper_rejected == 1, "tamper rejected once");
        check(r.pings_answered == 1, "ping answered once");
        check(!r.host_transitions.empty() && !r.client_transitions.empty(),
              "transitions logged");
        // Deterministic rerun.
        auto r2 = session_lifecycle::run_synthetic_lifecycle();
        check(r2.host_transitions == r.host_transitions,
              "lifecycle deterministic");
    }

    // --- Discord IPC: unknown stays unknown ---
    {
        discord_ipc::IpcFeed feed;
        auto stats = feed.feed(discord_ipc::synthetic_ipc_stream("unknown"), 0);
        check(stats.unknown_opcode_frames == 1, "unknown opcode counted");
        check(stats.unrecognized_payloads == 2,
              "unrecognized cmd + malformed counted");
        check(feed.connection() == discord::ConnectionState::Unknown,
              "unknown IPC stays Unknown");
        check(!feed.presence().recognized, "unknown presence unrecognized");
        check(!feed.benchmark_evidence(), "presence never benchmark evidence");
        std::string text = overlay::render_text_overlay(
            overlay::OverlayState{}, &feed.presence());
        check(text.find("Discord connection Unknown") != std::string::npos,
              "overlay shows Discord Unknown");
    }
    {
        discord_ipc::IpcFeed feed;
        feed.feed(discord_ipc::synthetic_ipc_stream("ready"), 0);
        check(feed.connection() == discord::ConnectionState::Ready,
              "ready stream reaches Ready");
        check(feed.presence().activity.present, "activity present");
        // Unknown after Ready must not invent a new state.
        feed.feed(discord_ipc::synthetic_ipc_stream("unknown"), 100);
        check(feed.connection() == discord::ConnectionState::Ready,
              "unknown after Ready does not promote or invent");
        feed.feed(discord_ipc::synthetic_ipc_stream("close"), 200);
        check(feed.connection() == discord::ConnectionState::Closed,
              "close frame closes");
    }
    {
        // Split frame across feeds: buffered, not guessed.
        discord_ipc::IpcFeed feed;
        auto stream = discord_ipc::synthetic_ipc_stream("ready");
        std::vector<std::uint8_t> first(stream.begin(), stream.begin() + 5);
        std::vector<std::uint8_t> rest(stream.begin() + 5, stream.end());
        auto s1 = feed.feed(first, 0);
        check(s1.frames_decoded == 0 && s1.buffered_bytes == 5,
              "partial frame buffered");
        check(feed.connection() == discord::ConnectionState::Unknown,
              "partial frame stays Unknown");
        feed.feed(rest, 10);
        check(feed.connection() == discord::ConnectionState::Ready,
              "completed split stream reaches Ready");
    }

    std::printf("div5 phase2 tests: %d checks, %d failures [SYNTHETIC]\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
