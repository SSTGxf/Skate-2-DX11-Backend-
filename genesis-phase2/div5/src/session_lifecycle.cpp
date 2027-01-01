#include "div5/session_lifecycle.hpp"

namespace div5::session_lifecycle {
namespace {

bool terminal(Phase p) {
    return p == Phase::Closed || p == Phase::Failed || p == Phase::Expired;
}

}  // namespace

const char* phase_name(Phase p) {
    switch (p) {
        case Phase::Idle: return "Idle";
        case Phase::Listening: return "Listening";
        case Phase::Connecting: return "Connecting";
        case Phase::Handshaking: return "Handshaking";
        case Phase::Authenticated: return "Authenticated";
        case Phase::Active: return "Active";
        case Phase::Closing: return "Closing";
        case Phase::Closed: return "Closed";
        case Phase::Failed: return "Failed";
        case Phase::Expired: return "Expired";
    }
    return "Idle";
}

// --- Host -----------------------------------------------------------------

Host::Host(LifecycleConfig cfg)
    : cfg_(cfg), channel_(cfg.session_key, cfg.session_id) {}

void Host::set_phase(Phase p, std::int64_t now_ms) {
    if (p == phase_) return;
    stats_.transitions.push_back(std::string(phase_name(phase_)) + "->" +
                                 phase_name(p) + "@" +
                                 std::to_string(now_ms) + "ms");
    phase_ = p;
    phase_since_ms_ = now_ms;
}

std::vector<std::uint8_t> Host::make_packet(session::PacketType type,
                                            std::int64_t now_ms) {
    session::Packet pkt;
    pkt.type = type;
    pkt.session_id = cfg_.session_id;
    pkt.client_id = 0;  // Host.
    pkt.seq = next_seq_++;
    pkt.tick = pkt.seq;
    pkt.send_time_ms = now_ms;
    stats_.packets_sent++;
    return session::encode_packet(pkt, cfg_.session_key);
}

void Host::start(std::int64_t now_ms) {
    if (phase_ == Phase::Idle) set_phase(Phase::Listening, now_ms);
}

void Host::close(std::int64_t now_ms) {
    if (!terminal(phase_)) set_phase(Phase::Closed, now_ms);
}

void Host::tick(std::int64_t now_ms) {
    if (phase_ == Phase::Handshaking &&
        now_ms - phase_since_ms_ > cfg_.handshake_timeout_ms)
        set_phase(Phase::Expired, now_ms);
    else if ((phase_ == Phase::Authenticated || phase_ == Phase::Active) &&
             now_ms - last_packet_ms_ > cfg_.active_timeout_ms)
        set_phase(Phase::Expired, now_ms);
}

std::optional<std::vector<std::uint8_t>> Host::receive(
    const std::vector<std::uint8_t>& bytes, std::int64_t now_ms) {
    if (terminal(phase_) || phase_ == Phase::Idle) {
        stats_.packets_rejected++;
        return std::nullopt;
    }
    auto r = channel_.receive(bytes, now_ms);
    if (!r.accepted || !r.packet) {
        stats_.packets_rejected++;
        return std::nullopt;
    }
    const session::Packet& pkt = *r.packet;
    auto violation = [&]() {
        stats_.packets_rejected++;
        stats_.lifecycle_violations++;
        if (stats_.lifecycle_violations >= cfg_.max_violations)
            set_phase(Phase::Failed, now_ms);
        return std::nullopt;
    };
    switch (pkt.type) {
        case session::PacketType::Hello:
            if (phase_ != Phase::Listening) return violation();
            stats_.packets_accepted++;
            last_packet_ms_ = now_ms;
            set_phase(Phase::Handshaking, now_ms);
            return make_packet(session::PacketType::Auth, now_ms);
        case session::PacketType::Auth:
            if (phase_ != Phase::Handshaking) return violation();
            stats_.packets_accepted++;
            last_packet_ms_ = now_ms;
            set_phase(Phase::Authenticated, now_ms);
            return make_packet(session::PacketType::Auth, now_ms);
        case session::PacketType::State:
        case session::PacketType::Input:
            if (phase_ != Phase::Authenticated && phase_ != Phase::Active)
                return violation();  // State before Auth is rejected.
            stats_.packets_accepted++;
            last_packet_ms_ = now_ms;
            last_transform_ = pkt.transform;
            set_phase(Phase::Active, now_ms);
            return std::nullopt;
        case session::PacketType::Ping:
            if (phase_ != Phase::Authenticated && phase_ != Phase::Active)
                return violation();
            stats_.packets_accepted++;
            stats_.pings_answered++;
            last_packet_ms_ = now_ms;
            return make_packet(session::PacketType::Pong, now_ms);
        case session::PacketType::Bye: {
            stats_.packets_accepted++;
            last_packet_ms_ = now_ms;
            set_phase(Phase::Closing, now_ms);
            auto ack = make_packet(session::PacketType::Bye, now_ms);
            set_phase(Phase::Closed, now_ms);
            return ack;
        }
        case session::PacketType::Pong:
            return violation();  // Host never pings in this lifecycle.
    }
    return violation();
}

// --- Client ---------------------------------------------------------------

Client::Client(LifecycleConfig cfg, std::uint32_t client_id)
    : cfg_(cfg),
      client_id_(client_id),
      channel_(cfg.session_key, cfg.session_id) {}

void Client::set_phase(Phase p, std::int64_t now_ms) {
    if (p == phase_) return;
    stats_.transitions.push_back(std::string(phase_name(phase_)) + "->" +
                                 phase_name(p) + "@" +
                                 std::to_string(now_ms) + "ms");
    phase_ = p;
    phase_since_ms_ = now_ms;
}

std::vector<std::uint8_t> Client::make_packet(session::PacketType type,
                                              std::int64_t now_ms) {
    session::Packet pkt;
    pkt.type = type;
    pkt.session_id = cfg_.session_id;
    pkt.client_id = client_id_;
    pkt.seq = next_seq_++;
    pkt.tick = pkt.seq;
    pkt.send_time_ms = now_ms;
    stats_.packets_sent++;
    return session::encode_packet(pkt, cfg_.session_key);
}

std::vector<std::uint8_t> Client::connect(std::int64_t now_ms) {
    set_phase(Phase::Connecting, now_ms);
    last_packet_ms_ = now_ms;
    return make_packet(session::PacketType::Hello, now_ms);
}

std::optional<std::vector<std::uint8_t>> Client::receive(
    const std::vector<std::uint8_t>& bytes, std::int64_t now_ms) {
    if (terminal(phase_) || phase_ == Phase::Idle) {
        stats_.packets_rejected++;
        return std::nullopt;
    }
    auto r = channel_.receive(bytes, now_ms);
    if (!r.accepted || !r.packet) {
        stats_.packets_rejected++;
        return std::nullopt;
    }
    const session::Packet& pkt = *r.packet;
    auto violation = [&]() {
        stats_.packets_rejected++;
        stats_.lifecycle_violations++;
        if (stats_.lifecycle_violations >= cfg_.max_violations)
            set_phase(Phase::Failed, now_ms);
        return std::nullopt;
    };
    switch (pkt.type) {
        case session::PacketType::Auth:
            if (phase_ == Phase::Connecting) {
                stats_.packets_accepted++;
                last_packet_ms_ = now_ms;
                set_phase(Phase::Handshaking, now_ms);
                return make_packet(session::PacketType::Auth, now_ms);
            }
            if (phase_ == Phase::Handshaking) {
                stats_.packets_accepted++;
                last_packet_ms_ = now_ms;
                set_phase(Phase::Authenticated, now_ms);
                return std::nullopt;
            }
            return violation();
        case session::PacketType::Pong:
            if (phase_ != Phase::Authenticated && phase_ != Phase::Active)
                return violation();
            stats_.packets_accepted++;
            last_packet_ms_ = now_ms;
            return std::nullopt;
        case session::PacketType::Bye:
            stats_.packets_accepted++;
            last_packet_ms_ = now_ms;
            set_phase(Phase::Closed, now_ms);
            return std::nullopt;
        default:
            return violation();
    }
}

std::vector<std::uint8_t> Client::send_state(const session::Transform& t,
                                             std::int64_t now_ms) {
    session::Packet pkt;
    pkt.type = session::PacketType::State;
    pkt.session_id = cfg_.session_id;
    pkt.client_id = client_id_;
    pkt.seq = next_seq_++;
    pkt.tick = pkt.seq;
    pkt.send_time_ms = now_ms;
    pkt.transform = t;
    stats_.packets_sent++;
    if (phase_ == Phase::Authenticated) set_phase(Phase::Active, now_ms);
    return session::encode_packet(pkt, cfg_.session_key);
}

std::vector<std::uint8_t> Client::send_input(std::uint32_t input_bits,
                                             std::int64_t now_ms) {
    session::Packet pkt;
    pkt.type = session::PacketType::Input;
    pkt.session_id = cfg_.session_id;
    pkt.client_id = client_id_;
    pkt.seq = next_seq_++;
    pkt.tick = pkt.seq;
    pkt.send_time_ms = now_ms;
    pkt.input_bits = input_bits;
    stats_.packets_sent++;
    if (phase_ == Phase::Authenticated) set_phase(Phase::Active, now_ms);
    return session::encode_packet(pkt, cfg_.session_key);
}

std::vector<std::uint8_t> Client::send_ping(std::int64_t now_ms) {
    return make_packet(session::PacketType::Ping, now_ms);
}

std::vector<std::uint8_t> Client::disconnect(std::int64_t now_ms) {
    set_phase(Phase::Closing, now_ms);
    return make_packet(session::PacketType::Bye, now_ms);
}

void Client::tick(std::int64_t now_ms) {
    if ((phase_ == Phase::Connecting || phase_ == Phase::Handshaking) &&
        now_ms - phase_since_ms_ > cfg_.handshake_timeout_ms)
        set_phase(Phase::Expired, now_ms);
    else if ((phase_ == Phase::Authenticated || phase_ == Phase::Active) &&
             now_ms - last_packet_ms_ > cfg_.active_timeout_ms)
        set_phase(Phase::Expired, now_ms);
}

// --- Synthetic run ----------------------------------------------------------

SyntheticLifecycleResult run_synthetic_lifecycle() {
    SyntheticLifecycleResult out;
    LifecycleConfig cfg;
    Host host(cfg);
    Client client(cfg, 7);
    host.start(0);

    // Illegal: State before Hello/Auth must be rejected by lifecycle.
    session::Transform t;
    t.pos = {1.0, 0.0, 2.0};
    auto early = client.send_state(t, 10);
    std::uint64_t before = host.stats().lifecycle_violations;
    host.receive(early, 10);
    out.state_before_auth_rejected =
        host.stats().lifecycle_violations - before;

    // Clean handshake: Hello -> Auth challenge -> Auth -> Auth accept.
    auto hello = client.connect(100);
    auto challenge = host.receive(hello, 100);
    auto auth = challenge ? client.receive(*challenge, 110) : std::nullopt;
    auto accept = auth ? host.receive(*auth, 120) : std::nullopt;
    if (accept) client.receive(*accept, 130);

    // Active traffic, then a replay and a tampered packet.
    auto state1 = client.send_state(t, 200);
    host.receive(state1, 200);
    out.states_accepted = host.stats().packets_accepted;
    before = host.stats().packets_rejected;
    host.receive(state1, 210);  // Replay: same seq.
    out.replay_rejected = host.stats().packets_rejected - before;
    auto tampered = client.send_input(0x1, 220);
    tampered[tampered.size() - 1] ^= 0xFF;
    before = host.stats().packets_rejected;
    host.receive(tampered, 220);
    out.tamper_rejected = host.stats().packets_rejected - before;
    host.receive(client.send_input(0x2, 230), 230);

    auto ping = client.send_ping(300);
    auto pong = host.receive(ping, 300);
    if (pong) client.receive(*pong, 310);
    out.pings_answered = host.stats().pings_answered;

    auto bye = client.disconnect(400);
    auto ack = host.receive(bye, 400);
    if (ack) client.receive(*ack, 410);

    out.host_final = host.phase();
    out.client_final = client.phase();
    out.host_transitions = host.stats().transitions;
    out.client_transitions = client.stats().transitions;

    // Second pair: handshake stalls, both sides expire on tick.
    Host host2(cfg);
    Client client2(cfg, 8);
    host2.start(0);
    auto hello2 = client2.connect(0);
    auto challenge2 = host2.receive(hello2, 0);
    if (challenge2) client2.receive(*challenge2, 10);
    client2.tick(cfg.handshake_timeout_ms + 100);
    out.expired_client_final = client2.phase();
    return out;
}

}  // namespace div5::session_lifecycle
