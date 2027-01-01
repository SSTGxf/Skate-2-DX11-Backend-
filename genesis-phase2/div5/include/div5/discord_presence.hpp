#pragma once
// Discord Rich Presence / RPC state parser + reconnect policy.
//
// Core rule: unknown stays unknown. Unrecognized commands, events, activity
// types, or missing fields parse to Unknown/absent; they are never guessed
// into a known state, and presence is never benchmark/gameplay evidence
// (see benchmark_evidence_from_presence()). No Discord client is contacted;
// payloads in tests are synthetic strings.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace div5::discord {

enum class ConnectionState {
    Unknown,
    Disconnected,
    Connecting,
    Handshaking,
    Ready,
    Closed,
    Error,
};
const char* connection_name(ConnectionState s);

enum class ActivityKind {
    Unknown,
    Playing,
    Streaming,
    Listening,
    Watching,
    Competing,
};
const char* activity_name(ActivityKind k);

struct Activity {
    bool present = false;  // An activity object was actually in the payload.
    ActivityKind kind = ActivityKind::Unknown;
    std::optional<std::string> name;
    std::optional<std::string> details;
    std::optional<std::string> state;
    std::optional<std::string> application_id;
    std::optional<std::int64_t> start_timestamp;
    std::optional<std::int64_t> end_timestamp;
    std::optional<std::int64_t> party_current;
    std::optional<std::int64_t> party_max;
    std::optional<std::string> large_image;
    std::optional<std::string> small_image;
};

struct PresenceState {
    ConnectionState connection = ConnectionState::Unknown;
    Activity activity;
    std::optional<std::string> user_id;
    std::optional<std::string> username;
    std::optional<std::string> raw_cmd;
    std::optional<std::string> raw_evt;
    std::optional<std::int64_t> error_code;
    std::optional<std::string> error_message;
    // False when the payload was malformed or its cmd/evt was unrecognized.
    // Such payloads classify as Unknown, full stop.
    bool recognized = false;
};

// Parse one Discord RPC JSON payload (DISPATCH/READY, SET_ACTIVITY,
// ERROR, ...). Malformed JSON => recognized=false, connection=Unknown.
PresenceState parse_presence_payload(const std::string& json);

// Presence can never confirm gameplay/screen state for a benchmark.
inline bool benchmark_evidence_from_presence(const PresenceState&) {
    return false;
}

// --- IPC framing (opcode + length, little-endian) ------------------------

enum class IpcOpcode : std::uint32_t {
    Handshake = 0,
    Frame = 1,
    Close = 2,
    Ping = 3,
    Pong = 4,
    Unknown = 0xFFFFFFFFu,
};
IpcOpcode opcode_from_u32(std::uint32_t v);  // Unlisted values => Unknown.

std::vector<std::uint8_t> encode_ipc_frame(IpcOpcode op,
                                           const std::string& payload);
struct IpcFrame {
    IpcOpcode opcode = IpcOpcode::Unknown;
    std::uint32_t raw_opcode = 0;
    std::string payload;
    std::size_t bytes_consumed = 0;
};
// Nullopt on incomplete header/payload or absurd length (>1 MiB).
std::optional<IpcFrame> decode_ipc_frame(const std::vector<std::uint8_t>& bytes,
                                         std::size_t offset = 0);

// --- Tracker + reconnect -------------------------------------------------

struct ReconnectPolicy {
    std::int64_t base_delay_ms = 500;
    std::int64_t max_delay_ms = 30000;
    std::uint32_t max_attempts = 0;  // 0 = retry indefinitely.
    std::uint64_t jitter_seed = 0xD15C0ull;
};

class PresenceTracker {
public:
    explicit PresenceTracker(ReconnectPolicy policy = {});

    // Apply a payload. Unrecognized payloads never promote the connection
    // state: from Unknown it stays Unknown. Returns the parsed state.
    PresenceState apply_payload(const std::string& json, std::int64_t now_ms);
    void mark_connecting(std::int64_t now_ms);
    void mark_handshaking(std::int64_t now_ms);
    void mark_disconnected(std::int64_t now_ms);  // Schedules reconnect.
    void mark_closed(std::int64_t now_ms);        // No reconnect (clean close).

    ConnectionState connection() const { return state_.connection; }
    const PresenceState& state() const { return state_; }
    bool last_payload_recognized() const { return last_recognized_; }
    std::uint32_t reconnect_attempts() const { return attempts_; }
    // Deterministic exponential backoff with seeded jitter for an attempt.
    std::int64_t reconnect_delay_ms(std::uint32_t attempt) const;
    std::optional<std::int64_t> next_reconnect_at_ms() const {
        return next_reconnect_at_;
    }
    bool should_reconnect(std::int64_t now_ms) const;

private:
    ReconnectPolicy policy_;
    PresenceState state_;
    bool last_recognized_ = false;
    std::uint32_t attempts_ = 0;
    std::optional<std::int64_t> next_reconnect_at_;
};

}  // namespace div5::discord
