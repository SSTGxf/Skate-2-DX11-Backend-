#pragma once
// Project Session lifecycle: synthetic host and client state machines
// over the Phase I authenticated packet protocol. In-process loopback
// only: no sockets, no real clients, no latency claim. Lifecycle is
// Hello -> Auth -> Active (State/Input/Ping/Pong) -> Bye -> Closed,
// with Failed/Expired exits. Packets that arrive in the wrong phase
// (e.g. State before Auth) are rejected and counted, never accepted
// by guessing intent.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "div5/session_protocol.hpp"

namespace div5::session_lifecycle {

enum class Phase {
    Idle,
    Listening,    // Host only.
    Connecting,   // Client only.
    Handshaking,  // Hello seen/sent, Auth outstanding.
    Authenticated,
    Active,       // First State/Input accepted.
    Closing,      // Bye sent or received, awaiting close.
    Closed,
    Failed,       // Auth failure or protocol violation cap reached.
    Expired,      // No packet inside the phase timeout.
};
const char* phase_name(Phase p);

struct LifecycleConfig {
    std::uint64_t session_id = 0x5E5510ull;
    std::vector<std::uint8_t> session_key{1, 2, 3, 4, 5, 6, 7, 8};
    std::int64_t handshake_timeout_ms = 5000;
    std::int64_t active_timeout_ms = 15000;
    std::uint32_t max_violations = 8;
};

struct EndpointStats {
    std::uint64_t packets_sent = 0;
    std::uint64_t packets_accepted = 0;
    std::uint64_t packets_rejected = 0;
    std::uint64_t lifecycle_violations = 0;
    std::uint64_t pings_answered = 0;
    std::vector<std::string> transitions;  // "Idle->Listening@0ms" etc.
};

class Host {
public:
    explicit Host(LifecycleConfig cfg);
    void start(std::int64_t now_ms);
    // Feed one wire packet; returns a wire reply when the lifecycle
    // produces one (Auth challenge, Pong, Bye acknowledgement).
    std::optional<std::vector<std::uint8_t>> receive(
        const std::vector<std::uint8_t>& bytes, std::int64_t now_ms);
    void tick(std::int64_t now_ms);  // Timeout enforcement.
    void close(std::int64_t now_ms);
    Phase phase() const { return phase_; }
    const EndpointStats& stats() const { return stats_; }
    std::optional<session::Transform> last_client_transform() const {
        return last_transform_;
    }

private:
    void set_phase(Phase p, std::int64_t now_ms);
    std::vector<std::uint8_t> make_packet(session::PacketType type,
                                          std::int64_t now_ms);
    LifecycleConfig cfg_;
    Phase phase_ = Phase::Idle;
    session::AuthenticatedChannel channel_;
    EndpointStats stats_;
    std::uint64_t next_seq_ = 1;
    std::int64_t phase_since_ms_ = 0;
    std::int64_t last_packet_ms_ = 0;
    std::optional<session::Transform> last_transform_;
};

class Client {
public:
    Client(LifecycleConfig cfg, std::uint32_t client_id);
    std::vector<std::uint8_t> connect(std::int64_t now_ms);  // Hello.
    std::optional<std::vector<std::uint8_t>> receive(
        const std::vector<std::uint8_t>& bytes, std::int64_t now_ms);
    std::vector<std::uint8_t> send_state(const session::Transform& t,
                                         std::int64_t now_ms);
    std::vector<std::uint8_t> send_input(std::uint32_t input_bits,
                                         std::int64_t now_ms);
    std::vector<std::uint8_t> send_ping(std::int64_t now_ms);
    std::vector<std::uint8_t> disconnect(std::int64_t now_ms);  // Bye.
    void tick(std::int64_t now_ms);
    Phase phase() const { return phase_; }
    const EndpointStats& stats() const { return stats_; }

private:
    void set_phase(Phase p, std::int64_t now_ms);
    std::vector<std::uint8_t> make_packet(session::PacketType type,
                                          std::int64_t now_ms);
    LifecycleConfig cfg_;
    std::uint32_t client_id_;
    Phase phase_ = Phase::Idle;
    session::AuthenticatedChannel channel_;
    EndpointStats stats_;
    std::uint64_t next_seq_ = 1;
    std::int64_t phase_since_ms_ = 0;
    std::int64_t last_packet_ms_ = 0;
};

struct SyntheticLifecycleResult {
    Phase host_final = Phase::Idle;
    Phase client_final = Phase::Idle;
    Phase expired_client_final = Phase::Idle;
    std::uint64_t state_before_auth_rejected = 0;
    std::uint64_t replay_rejected = 0;
    std::uint64_t tamper_rejected = 0;
    std::uint64_t states_accepted = 0;
    std::uint64_t pings_answered = 0;
    std::vector<std::string> host_transitions;
    std::vector<std::string> client_transitions;
};

// Deterministic synthetic host/client run: clean lifecycle plus an
// early-State violation, a replay, a tampered packet, ping/pong, Bye,
// and a second client that handshakes then expires. SYNTHETIC evidence.
SyntheticLifecycleResult run_synthetic_lifecycle();

}  // namespace div5::session_lifecycle
