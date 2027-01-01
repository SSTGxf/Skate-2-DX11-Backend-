// Division V synthetic tests. Everything here runs offline on the VM with
// injected clocks and synthetic payloads/clients. No Skate launch, no PC,
// no Discord client, no sockets. Seth's stop on Skate physical tests stands.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "div5/crypto.hpp"
#include "div5/discord_presence.hpp"
#include "div5/edram.hpp"
#include "div5/pacing.hpp"
#include "div5/screen_state.hpp"
#include "div5/session_protocol.hpp"

static int g_checks = 0;
static int g_failures = 0;
static const char* g_section = "";

#define SECTION(name)                              \
    do {                                           \
        g_section = name;                          \
        std::printf("[section] %s\n", name);       \
    } while (0)
#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__,        \
                        g_section, #cond);                                 \
        }                                                                  \
    } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(std::fabs((a) - (b)) <= (eps))

using namespace div5;

static void test_edram() {
    SECTION("edram residency budget");
    edram::ResidencyBudget budget;  // 10 MiB Xbox 360 EDRAM.
    CHECK(budget.capacity() == 10ull * 1024 * 1024);
    // 1280x720 RGBA8 = 3,686,400 bytes; depth same; 4x MSAA color = 14.7 MB
    // which alone exceeds EDRAM and must be rejected, not partially assumed.
    edram::SurfaceDesc color{"color", edram::SurfaceKind::Color, 1280, 720, 4, 1, true, 10};
    edram::SurfaceDesc depth{"depth", edram::SurfaceKind::Depth, 1280, 720, 4, 1, true, 10};
    edram::SurfaceDesc msaa{"msaa4x", edram::SurfaceKind::MsaaColor, 1280, 720, 4, 4, false, 5};
    CHECK(color.bytes() == 3686400ull);
    CHECK(msaa.bytes() == 14745600ull);
    std::string err;
    CHECK(budget.admit(color, &err));
    CHECK(budget.admit(depth, &err));
    CHECK(!budget.admit(msaa, &err));
    CHECK(err == "exceeds_capacity");
    CHECK(!budget.admit(color, &err));  // duplicate
    CHECK(err == "already_resident");
    CHECK(budget.used() == 7372800ull);
    CHECK(budget.peak_used() == budget.used());

    // Eviction: low-priority unpinned surfaces go first, pinned never do,
    // and a failed eviction plan leaves the budget untouched.
    edram::ResidencyBudget small(1000);
    CHECK(small.admit({"pin", edram::SurfaceKind::Color, 10, 5, 4, 1, true, 1}));
    CHECK(small.admit({"old", edram::SurfaceKind::Color, 10, 5, 4, 1, false, 1}));
    CHECK(small.admit({"newer", edram::SurfaceKind::Color, 10, 5, 4, 1, false, 2}));
    std::vector<std::string> evicted;
    // 700-byte surface at priority 5: evicts old(200) then newer(200).
    CHECK(small.admit_with_eviction(
        {"big", edram::SurfaceKind::Color, 25, 7, 4, 1, false, 5}, &evicted, &err));
    CHECK(evicted.size() == 2 && evicted[0] == "old" && evicted[1] == "newer");
    CHECK(small.contains("pin") && small.contains("big"));
    // Priority-0 newcomer may not evict anything; state unchanged on failure.
    std::uint64_t used_before = small.used();
    CHECK(!small.admit_with_eviction(
        {"huge", edram::SurfaceKind::Color, 25, 10, 4, 1, false, 0}, &evicted, &err));
    CHECK(small.used() == used_before && small.contains("big"));
    CHECK(small.release("big"));
    CHECK(!small.release("big"));
    edram::SurfaceDesc bad{"bad", edram::SurfaceKind::Color, 0, 720, 4, 1, false, 0};
    CHECK(bad.bytes() == 0);
    CHECK(!small.admit(bad, &err) && err == "invalid_geometry");

    SECTION("edram dirty tiles + resolve plan");
    edram::DirtyTileTracker tiles(1280, 720, 128, 128);
    CHECK(tiles.tiles_x() == 10 && tiles.tiles_y() == 6);
    tiles.mark_rect(0, 0, 128, 128, 1);          // tile (0,0)
    tiles.mark_rect(120, 120, 32, 32, 5);        // spans 4 tiles, prio 5
    tiles.mark_rect(-500, -500, 100, 100);       // fully off-surface: no-op
    tiles.mark_rect(5000, 0, 10, 10);            // off-surface: no-op
    CHECK(tiles.dirty_count() == 4);
    CHECK(tiles.is_dirty(0, 0) && tiles.is_dirty(1, 1));
    CHECK(!tiles.is_dirty(2, 0));
    // Re-dirtying keeps highest priority.
    tiles.mark_tile(1, 1, 0);
    auto ordered = tiles.ordered();
    CHECK(ordered.front().priority == 5);
    CHECK(tiles.tile_bytes(4, 1) == 65536ull);
    CHECK(tiles.dirty_bytes(4, 1) == 4 * 65536ull);

    // Budget for 2 tiles/frame: top-2 priority resolve, rest deferred.
    auto plan = edram::plan_resolves(tiles, tiles.tile_bytes(4, 1),
                                     2 * tiles.tile_bytes(4, 1));
    CHECK(plan.bytes_planned == 2 * 65536ull);
    CHECK(plan.deferred.size() == 2);
    CHECK(plan.bytes_deferred == 2 * 65536ull);
    CHECK(plan.oversize_batches == 0);
    // Batch size cap splits batches without deferring.
    tiles.clear();
    tiles.mark_all(0);
    CHECK(tiles.dirty_count() == 60);
    plan = edram::plan_resolves(tiles, 100, 100000, 16);
    CHECK(plan.batches.size() == 4);  // 16+16+16+12
    CHECK(plan.deferred.empty());
    // Oversize tile: scheduled alone once, rest deferred, never dropped.
    plan = edram::plan_resolves(tiles, 1000, 500);
    CHECK(plan.oversize_batches == 1);
    CHECK(plan.batches.size() == 1 && plan.batches[0].size() == 1);
    CHECK(plan.deferred.size() == 59);
    // Zero budget with normal tiles defers everything.
    plan = edram::plan_resolves(tiles, 100, 0);
    CHECK(plan.batches.empty() && plan.deferred.size() == 60);
}

static void test_pacing() {
    SECTION("frame pacing limiter (synthetic clock)");
    pacing::FramePacer pacer(60.0);
    CHECK(pacer.interval_ns() == 16666667ull);
    auto d0 = pacer.acquire(1'000'000'000ull);
    CHECK(d0.wait_ns == 0 && !d0.resynced);
    // Arriving 1 ms after the slot: wait ~15.667 ms for the next slot.
    auto d1 = pacer.acquire(1'001'000'000ull);
    CHECK(d1.wait_ns == 15666667ull);
    CHECK(d1.slot_ns == 1'016'666'667ull);
    // On-time arrival at the following slot.
    auto d2 = pacer.acquire(1'033'333'334ull);
    CHECK(d2.wait_ns == 0 && !d2.missed_deadline);
    // Slightly late (< half interval past slot): present now, keep phase.
    auto d3 = pacer.acquire(1'050'000'001ull + 4'000'000ull);
    CHECK(d3.wait_ns == 0 && !d3.resynced);
    // Very late (>3 intervals): resync, counted, no catch-up burst.
    std::uint64_t late_now = d3.slot_ns + 10 * pacer.interval_ns();
    auto d4 = pacer.acquire(late_now);
    CHECK(d4.resynced && d4.wait_ns == 0 && d4.missed_deadline);
    CHECK(pacer.resyncs() == 1);
    CHECK(pacer.missed_deadlines() >= 1);
    auto d5 = pacer.acquire(late_now + 1'000'000ull);
    CHECK(d5.wait_ns == pacer.interval_ns() - 1'000'000ull);

    // Measured pacing from synthetic present timestamps.
    pacing::FramePacer measured(60.0);
    for (int i = 0; i <= 120; ++i)
        CHECK(measured.record_present(
            static_cast<std::uint64_t>(i) * measured.interval_ns()));
    auto fps = measured.measured_fps_ema();
    CHECK(fps.has_value());
    CHECK_NEAR(*fps, 60.0, 0.01);
    CHECK(measured.max_jitter_ns() <= 1);
    CHECK(!measured.record_present(0));  // non-monotonic rejected

    SECTION("fps classification: target is not a result");
    auto cls = pacing::classify_fps();
    CHECK(cls.target_guest_fps.value == 60.0);
    CHECK(cls.target_guest_fps.evidence == pacing::Evidence::Target);
    CHECK(!cls.target_guest_fps.is_result());
    CHECK_NEAR(cls.historical_pilot.value, 46.244, 1e-9);
    CHECK(cls.historical_pilot.evidence == pacing::Evidence::Historical);
    CHECK(cls.historical_pilot.is_result());
    CHECK(!cls.measured.has_value());  // Nothing measured => nothing claimed.
    auto cls_syn = pacing::classify_fps(59.94);
    CHECK(cls_syn.measured.has_value());
    CHECK(cls_syn.measured->evidence == pacing::Evidence::Synthetic);
    CHECK(std::string(pacing::evidence_name(pacing::Evidence::Target)) ==
          "TARGET");
}

static screen::Observation obs(std::int64_t t, screen::ScreenState s,
                               double conf = 0.95,
                               screen::EvidenceSource src =
                                   screen::EvidenceSource::AutomatedVision,
                               const char* highlighted = "") {
    screen::Observation o;
    o.t_ms = t;
    o.state = s;
    o.confidence = conf;
    o.source = src;
    o.highlighted_item = highlighted;
    return o;
}

static void test_screen_state() {
    SECTION("screen-state benchmark validator");
    using namespace screen;
    ScreenStateValidator v;
    CHECK(v.state_at(0) == ScreenState::Unknown);
    CHECK(!v.can_send_navigation_input(0));
    CHECK(v.must_stop_inputs(0));
    // Happy path: Press START -> menu -> Continue Career -> loading -> game.
    CHECK(v.observe(obs(0, ScreenState::PressStart)));
    CHECK(v.can_send_navigation_input(0));
    CHECK(!v.can_send_skating_input(0));
    CHECK(v.observe(obs(500, ScreenState::MainMenu)));
    CHECK(v.observe(obs(1000, ScreenState::ContinueCareerHighlighted, 0.95,
                        EvidenceSource::AutomatedVision, "Continue Career")));
    CHECK(v.can_send_navigation_input(1000));
    CHECK(v.observe(obs(1500, ScreenState::Loading)));
    CHECK(!v.can_send_navigation_input(1500));
    CHECK(v.observe(obs(3000, ScreenState::Gameplay)));
    // One gameplay frame is not confirmation.
    CHECK(!v.can_send_skating_input(3000));
    CHECK(!v.can_start_benchmark_timing(3000));
    CHECK(v.observe(obs(3016, ScreenState::Gameplay)));
    CHECK(!v.can_send_skating_input(3016));
    CHECK(v.observe(obs(3033, ScreenState::Gameplay)));
    CHECK(v.can_send_skating_input(3033));
    CHECK(v.can_start_benchmark_timing(3033));
    // Staleness decays to Unknown and re-blocks input.
    CHECK(v.state_at(3033 + 2001) == ScreenState::Unknown);
    CHECK(!v.can_send_skating_input(3033 + 2001));
    CHECK(v.must_stop_inputs(3033 + 2001));

    // Wrong highlight is MainMenu, not Continue Career.
    ScreenStateValidator v2;
    v2.observe(obs(0, ScreenState::PressStart));
    v2.observe(obs(100, ScreenState::ContinueCareerHighlighted, 0.95,
                   EvidenceSource::AutomatedVision, "Options"));
    CHECK(v2.state_at(100) == ScreenState::MainMenu);

    // Low confidence: unknown stays unknown.
    ScreenStateValidator v3;
    v3.observe(obs(0, ScreenState::PressStart));
    CHECK(!v3.observe(obs(100, ScreenState::Gameplay, 0.40)));
    CHECK(v3.state_at(100) == ScreenState::Unknown);
    CHECK(v3.last_rejection() == "low_confidence");

    // Invalid jump Unknown -> Gameplay is rejected outright.
    ScreenStateValidator v4;
    CHECK(!v4.observe(obs(0, ScreenState::Gameplay)));
    CHECK(v4.state_at(0) == ScreenState::Unknown);

    // Manual screenshot never confirms gameplay; blind timer never counts.
    ScreenStateValidator v5;
    v5.observe(obs(0, ScreenState::PressStart));
    v5.observe(obs(100, ScreenState::MainMenu));
    v5.observe(obs(200, ScreenState::Loading));
    CHECK(!v5.observe(obs(300, ScreenState::Gameplay, 1.0,
                          EvidenceSource::ManualScreenshot)));
    CHECK(v5.saw_manual_screenshot());
    CHECK(!v5.can_start_benchmark_timing(300));
    CHECK(!v5.observe(obs(400, ScreenState::Gameplay, 1.0,
                          EvidenceSource::BlindTimer)));
    CHECK(!v5.can_send_skating_input(400));

    // Death stops everything immediately, whatever was claimed.
    ScreenStateValidator v6;
    v6.observe(obs(0, ScreenState::PressStart));
    v6.observe(obs(100, ScreenState::MainMenu));
    v6.observe(obs(200, ScreenState::Loading));
    v6.observe(obs(300, ScreenState::Gameplay));
    v6.observe(obs(316, ScreenState::Gameplay));
    v6.observe(obs(333, ScreenState::Gameplay));
    CHECK(v6.can_send_skating_input(333));
    Observation dead = obs(400, ScreenState::Gameplay);
    dead.process_alive = false;
    CHECK(v6.observe(dead));
    CHECK(v6.process_dead());
    CHECK(v6.must_stop_inputs(400));
    CHECK(!v6.can_send_skating_input(400));
    CHECK(!v6.observe(obs(500, ScreenState::PressStart)));  // after death

    SECTION("trace validation");
    std::vector<Observation> good_obs = {
        obs(0, ScreenState::PressStart), obs(500, ScreenState::MainMenu),
        obs(1000, ScreenState::ContinueCareerHighlighted, 0.95,
            EvidenceSource::AutomatedVision, "Continue Career"),
        obs(1500, ScreenState::Loading), obs(3000, ScreenState::Gameplay),
        obs(3016, ScreenState::Gameplay), obs(3033, ScreenState::Gameplay),
        obs(4000, ScreenState::Gameplay), obs(5000, ScreenState::Gameplay),
    };
    std::vector<InputEvent> good_in = {
        {100, InputKind::Navigation}, {1100, InputKind::Navigation},
        {3100, InputKind::BenchmarkStart}, {3200, InputKind::Skating},
        {5100, InputKind::BenchmarkStop},
    };
    auto verdict = validate_trace(good_obs, good_in);
    CHECK(verdict.valid);
    CHECK(verdict.benchmark_timing_valid);

    // The stopped-campaign failure shape: blind timed skating inputs while
    // still in menus, then inputs continuing after the game died.
    std::vector<Observation> bad_obs = {
        obs(0, ScreenState::PressStart), obs(500, ScreenState::MainMenu),
    };
    Observation died = obs(2000, ScreenState::Unknown);
    died.process_alive = false;
    bad_obs.push_back(died);
    std::vector<InputEvent> bad_in = {
        {600, InputKind::BenchmarkStart},   // timing in menu
        {700, InputKind::Skating},          // skating keys scroll the menu
        {2500, InputKind::Skating},         // input after death
    };
    verdict = validate_trace(bad_obs, bad_in);
    CHECK(!verdict.valid);
    CHECK(!verdict.benchmark_timing_valid);
    CHECK(verdict.violations.size() == 3);

    // Manual screenshot as the only gameplay proof.
    std::vector<Observation> manual_obs = {
        obs(0, ScreenState::PressStart), obs(100, ScreenState::MainMenu),
        obs(200, ScreenState::Loading),
        obs(300, ScreenState::Gameplay, 1.0, EvidenceSource::ManualScreenshot),
    };
    verdict = validate_trace(manual_obs, {{400, InputKind::BenchmarkStart}});
    CHECK(!verdict.valid);
    bool saw_manual_violation = false;
    for (auto& s : verdict.violations)
        if (s.rfind("manual_screenshot_as_proof", 0) == 0)
            saw_manual_violation = true;
    CHECK(saw_manual_violation);
}

static void test_crypto() {
    SECTION("sha256/hmac vectors");
    CHECK(crypto::to_hex(crypto::sha256(std::string("abc"))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(crypto::to_hex(crypto::sha256(std::string(""))) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    // RFC 4231 test case 1.
    std::vector<std::uint8_t> key(20, 0x0b);
    std::string data = "Hi There";
    auto tag = crypto::hmac_sha256(
        key, reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    CHECK(crypto::to_hex(tag) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
}

static void test_session() {
    SECTION("project session authenticated packets");
    std::vector<std::uint8_t> key = {'s','e','s','s','i','o','n','-','k','e','y'};
    session::Packet p;
    p.type = session::PacketType::State;
    p.session_id = 42;
    p.client_id = 7;
    p.seq = 100;
    p.tick = 55;
    p.send_time_ms = 10000;
    p.transform.pos = {1.5, -2.25, 3.0};
    p.transform.vel = {0.5, 0, -0.5};
    p.transform.rot = {0, 0.70710678, 0, 0.70710678};
    p.input_bits = 0xA5;
    auto wire = session::encode_packet(p, key);
    CHECK(wire.size() == session::kWirePacketBytes);
    auto decoded = session::decode_packet(wire, key, 42);
    CHECK(decoded.ok());
    CHECK(decoded.packet->client_id == 7 && decoded.packet->seq == 100);
    CHECK_NEAR(decoded.packet->transform.pos.x, 1.5, 1e-6);
    CHECK_NEAR(decoded.packet->transform.pos.y, -2.25, 1e-6);
    CHECK(decoded.packet->input_bits == 0xA5);

    // Tampered payload, tampered tag, wrong key, wrong session, truncation.
    auto tampered = wire;
    tampered[50] ^= 0x01;
    CHECK(session::decode_packet(tampered, key, 42).error ==
          session::DecodeError::BadTag);
    tampered = wire;
    tampered.back() ^= 0x01;
    CHECK(session::decode_packet(tampered, key, 42).error ==
          session::DecodeError::BadTag);
    std::vector<std::uint8_t> wrong_key = {'n','o','p','e'};
    CHECK(session::decode_packet(wire, wrong_key, 42).error ==
          session::DecodeError::BadTag);
    CHECK(session::decode_packet(wire, key, 43).error ==
          session::DecodeError::WrongSession);
    CHECK(session::decode_packet({1, 2, 3}, key, 42).error ==
          session::DecodeError::TooShort);
    tampered = wire;
    tampered[0] = 'X';
    CHECK(session::decode_packet(tampered, key, 42).error ==
          session::DecodeError::BadMagic);

    SECTION("replay window + authenticated channel");
    session::ReplayWindow rw;
    CHECK(rw.accept(10));
    CHECK(!rw.accept(10));       // duplicate
    CHECK(rw.accept(12));        // gap ok
    CHECK(rw.accept(11));        // out of order inside window
    CHECK(!rw.accept(11));
    CHECK(rw.accept(200));       // big jump resets window
    CHECK(!rw.accept(100));      // too old now
    CHECK(rw.accept(199));

    session::AuthenticatedChannel channel(key, 42, 5000);
    auto r1 = channel.receive(wire, 10100);
    CHECK(r1.accepted && r1.reason == "ok");
    auto r2 = channel.receive(wire, 10100);
    CHECK(!r2.accepted && r2.reason == "replay");
    session::Packet stale = p;
    stale.seq = 101;
    stale.send_time_ms = 1000;
    auto r3 = channel.receive(session::encode_packet(stale, key), 10100);
    CHECK(!r3.accepted && r3.reason == "stale");
    session::Packet future = p;
    future.seq = 102;
    future.send_time_ms = 99999;
    auto r4 = channel.receive(session::encode_packet(future, key), 10100);
    CHECK(!r4.accepted && r4.reason == "future");
    CHECK(channel.accepted() == 1 && channel.rejected() == 3);

    SECTION("snapshot interpolation");
    session::SnapshotBuffer buf;
    CHECK(buf.sample(0).mode == session::SampleMode::Empty);
    session::Snapshot a{1, 1000, {{0, 0, 0}, {10, 0, 0}, {0, 0, 0, 1}}};
    session::Snapshot b{2, 1100, {{1, 0, 0}, {10, 0, 0}, {0, 1, 0, 0}}};
    CHECK(buf.insert(b));        // out of order insert
    CHECK(buf.insert(a));
    CHECK(!buf.insert(a));       // duplicate tick dropped
    auto mid = buf.sample(1050);
    CHECK(mid.mode == session::SampleMode::Interpolated);
    CHECK_NEAR(mid.transform.pos.x, 0.5, 1e-9);
    double qn = std::sqrt(mid.transform.rot.x * mid.transform.rot.x +
                          mid.transform.rot.y * mid.transform.rot.y +
                          mid.transform.rot.z * mid.transform.rot.z +
                          mid.transform.rot.w * mid.transform.rot.w);
    CHECK_NEAR(qn, 1.0, 1e-9);
    CHECK(buf.sample(500).mode == session::SampleMode::BeforeFirst);
    auto extra = buf.sample(1200);  // 100 ms past newest: extrapolate.
    CHECK(extra.mode == session::SampleMode::Extrapolated);
    CHECK_NEAR(extra.transform.pos.x, 2.0, 1e-9);
    auto held = buf.sample(100000);  // Far past: hold at cap, no drift.
    CHECK(held.mode == session::SampleMode::Held);
    CHECK_NEAR(held.transform.pos.x, 1.0 + 10.0 * 0.250, 1e-9);

    SECTION("synthetic clients (deterministic, in-process)");
    session::SyntheticConfig cfg;
    auto res = session::run_synthetic_session(cfg);
    std::printf("synthetic: sent=%llu delivered=%llu lost=%llu rejected=%llu "
                "samples=%llu interp=%llu extrap=%llu held=%llu "
                "mean_err=%.4fm max_err=%.4fm [SYNTHETIC]\n",
                (unsigned long long)res.packets_sent,
                (unsigned long long)res.packets_delivered,
                (unsigned long long)res.packets_lost,
                (unsigned long long)res.packets_rejected_auth,
                (unsigned long long)res.samples,
                (unsigned long long)res.interpolated_samples,
                (unsigned long long)res.extrapolated_samples,
                (unsigned long long)res.held_samples, res.mean_error_m,
                res.max_error_m);
    CHECK(res.packets_sent > 0);
    CHECK(res.packets_delivered > 0);
    CHECK(res.packets_lost > 0);              // seeded 5% loss happened
    CHECK(res.packets_rejected_auth == 0);    // clean run: no auth failures
    CHECK(res.samples > 100);
    CHECK(res.interpolated_samples > res.samples / 2);
    CHECK(res.mean_error_m < 0.05);           // interp tracks truth closely
    CHECK(res.max_error_m < 0.5);
    // Deterministic: same seed, same result.
    auto res2 = session::run_synthetic_session(cfg);
    CHECK(res2.packets_sent == res.packets_sent);
    CHECK(res2.mean_error_m == res.mean_error_m);
    // Tamper injection: corrupted tags are rejected, never interpolated.
    session::SyntheticConfig tamper_cfg = cfg;
    tamper_cfg.tamper_every_n = 10;
    tamper_cfg.loss_rate = 0.0;
    auto tres = session::run_synthetic_session(tamper_cfg);
    CHECK(tres.packets_rejected_auth > 0);
    CHECK(tres.packets_delivered < tres.packets_sent);
    // Heavy loss still produces held/extrapolated samples, not crashes.
    session::SyntheticConfig lossy = cfg;
    lossy.loss_rate = 0.6;
    auto lres = session::run_synthetic_session(lossy);
    CHECK(lres.samples > 0);
    CHECK(lres.max_error_m < 5.0);
}

static void test_discord() {
    SECTION("discord rich presence parser");
    using namespace discord;
    auto ready = parse_presence_payload(
        R"({"cmd":"DISPATCH","evt":"READY","data":{"user":{"id":"123","username":"seth"}},"nonce":null})");
    CHECK(ready.recognized);
    CHECK(ready.connection == ConnectionState::Ready);
    CHECK(ready.user_id && *ready.user_id == "123");
    CHECK(ready.username && *ready.username == "seth");
    CHECK(!ready.activity.present);

    auto act = parse_presence_payload(
        R"({"cmd":"SET_ACTIVITY","data":{"activity":{"type":0,"name":"Skate","details":"Free skate","state":"In game","application_id":"999","timestamps":{"start":1700000000},"party":{"size":[2,4]},"assets":{"large_image":"cover","small_image":"board"}}}})");
    CHECK(act.recognized);
    CHECK(act.connection == ConnectionState::Ready);
    CHECK(act.activity.present);
    CHECK(act.activity.kind == ActivityKind::Playing);
    CHECK(act.activity.details && *act.activity.details == "Free skate");
    CHECK(act.activity.party_current && *act.activity.party_current == 2);
    CHECK(act.activity.party_max && *act.activity.party_max == 4);
    CHECK(act.activity.start_timestamp &&
          *act.activity.start_timestamp == 1700000000);
    // Even a "Skate / In game" presence is not benchmark evidence.
    CHECK(!benchmark_evidence_from_presence(act));

    // Cleared activity.
    auto cleared = parse_presence_payload(
        R"({"cmd":"SET_ACTIVITY","data":{"activity":null}})");
    CHECK(cleared.recognized && !cleared.activity.present);
    CHECK(cleared.connection == ConnectionState::Ready);

    SECTION("unknown stays unknown");
    // Unknown activity type: present but kind Unknown, fields not invented.
    auto weird = parse_presence_payload(
        R"({"cmd":"SET_ACTIVITY","data":{"activity":{"type":99}}})");
    CHECK(weird.activity.present);
    CHECK(weird.activity.kind == ActivityKind::Unknown);
    CHECK(!weird.activity.details.has_value());
    CHECK(!weird.activity.name.has_value());
    // Unknown cmd/evt.
    auto unknown = parse_presence_payload(
        R"({"cmd":"FUTURE_CMD","evt":"SOMETHING","data":{"activity":{"type":0,"name":"Skate"}}})");
    CHECK(!unknown.recognized);
    CHECK(unknown.connection == ConnectionState::Unknown);
    CHECK(!unknown.activity.present);
    // Malformed JSON, trailing garbage, non-object roots.
    for (const char* bad : {"", "{", "not json", R"({"cmd":"DISPATCH"}x)",
                            "[1,2,3]", "42", R"({"cmd":})"}) {
        auto parsed = parse_presence_payload(bad);
        CHECK(!parsed.recognized);
        CHECK(parsed.connection == ConnectionState::Unknown);
    }
    // Error payload.
    auto err = parse_presence_payload(
        R"({"cmd":"DISPATCH","evt":"ERROR","data":{"code":4000,"message":"bad request"}})");
    CHECK(err.recognized && err.connection == ConnectionState::Error);
    CHECK(err.error_code && *err.error_code == 4000);

    SECTION("ipc framing");
    auto frame = encode_ipc_frame(IpcOpcode::Handshake, R"({"v":1})");
    auto decoded = decode_ipc_frame(frame);
    CHECK(decoded.has_value());
    CHECK(decoded->opcode == IpcOpcode::Handshake);
    CHECK(decoded->payload == R"({"v":1})");
    CHECK(decoded->bytes_consumed == frame.size());
    // Two frames back to back.
    auto frame2 = encode_ipc_frame(IpcOpcode::Frame, "{}");
    frame.insert(frame.end(), frame2.begin(), frame2.end());
    auto second = decode_ipc_frame(frame, decoded->bytes_consumed);
    CHECK(second.has_value() && second->opcode == IpcOpcode::Frame);
    // Unknown opcode stays Unknown; truncated/absurd frames rejected.
    auto raw = encode_ipc_frame(static_cast<IpcOpcode>(77), "x");
    auto raw_decoded = decode_ipc_frame(raw);
    CHECK(raw_decoded.has_value() &&
          raw_decoded->opcode == IpcOpcode::Unknown &&
          raw_decoded->raw_opcode == 77);
    CHECK(!decode_ipc_frame({1, 2, 3}).has_value());
    std::vector<std::uint8_t> absurd = {1,0,0,0, 0xFF,0xFF,0xFF,0x7F};
    CHECK(!decode_ipc_frame(absurd).has_value());

    SECTION("presence tracker + reconnect backoff");
    PresenceTracker tracker;
    CHECK(tracker.connection() == ConnectionState::Unknown);
    // Garbage first: still Unknown, not promoted.
    tracker.apply_payload("garbage", 0);
    CHECK(tracker.connection() == ConnectionState::Unknown);
    CHECK(!tracker.last_payload_recognized());
    tracker.mark_connecting(0);
    CHECK(tracker.connection() == ConnectionState::Connecting);
    tracker.mark_handshaking(10);
    tracker.apply_payload(
        R"({"cmd":"DISPATCH","evt":"READY","data":{"user":{"id":"1","username":"s"}}})",
        20);
    CHECK(tracker.connection() == ConnectionState::Ready);
    CHECK(tracker.reconnect_attempts() == 0);
    // Unrecognized payload while Ready does not fabricate a new state.
    tracker.apply_payload(R"({"cmd":"NOPE"})", 30);
    CHECK(tracker.connection() == ConnectionState::Ready);
    CHECK(!tracker.last_payload_recognized());
    // Disconnect schedules reconnect with backoff; activity is cleared.
    tracker.apply_payload(
        R"({"cmd":"SET_ACTIVITY","data":{"activity":{"type":0,"name":"Skate"}}})",
        40);
    CHECK(tracker.state().activity.present);
    tracker.mark_disconnected(1000);
    CHECK(tracker.connection() == ConnectionState::Disconnected);
    CHECK(!tracker.state().activity.present);
    CHECK(tracker.next_reconnect_at_ms().has_value());
    std::int64_t at = *tracker.next_reconnect_at_ms();
    CHECK(at > 1000 && at <= 1000 + 500 + 125);
    CHECK(!tracker.should_reconnect(at - 1));
    CHECK(tracker.should_reconnect(at));
    // Backoff grows and caps; deterministic for a given attempt.
    CHECK(tracker.reconnect_delay_ms(0) == tracker.reconnect_delay_ms(0));
    CHECK(tracker.reconnect_delay_ms(3) > tracker.reconnect_delay_ms(0));
    CHECK(tracker.reconnect_delay_ms(30) <= 30000 + 7500);
    // Clean close: no reconnect.
    tracker.mark_closed(2000);
    CHECK(tracker.connection() == ConnectionState::Closed);
    CHECK(!tracker.should_reconnect(999999));
    // Max attempts honored.
    ReconnectPolicy limited;
    limited.max_attempts = 2;
    PresenceTracker t2(limited);
    t2.mark_disconnected(0);
    CHECK(t2.next_reconnect_at_ms().has_value());
    t2.mark_connecting(1000);
    t2.mark_disconnected(1000);
    CHECK(t2.next_reconnect_at_ms().has_value());
    t2.mark_connecting(2000);
    t2.mark_disconnected(2000);
    CHECK(!t2.next_reconnect_at_ms().has_value());
}

int main() {
    test_edram();
    test_pacing();
    test_screen_state();
    test_crypto();
    test_session();
    test_discord();
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    std::printf("classification: 60 guest FPS = TARGET (not a result); "
                "46.244 pilot = HISTORICAL (not reproduced); "
                "all numbers above = SYNTHETIC; physical = NOT MEASURED\n");
    return g_failures == 0 ? 0 : 1;
}
