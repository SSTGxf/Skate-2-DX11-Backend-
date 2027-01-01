#pragma once
// Project Session: authenticated packet protocol + snapshot interpolation,
// exercised by deterministic synthetic clients (in-process, no sockets).
//
// Every packet carries an HMAC-SHA256 tag over its header+payload under a
// per-session key. Receivers enforce session id, tag, anti-replay window,
// and timestamp skew before a snapshot may enter the interpolation buffer.
// Synthetic results are SYNTHETIC evidence, never network measurements.
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace div5::session {

struct Vec3 {
    double x = 0, y = 0, z = 0;
};
struct Quat {
    double x = 0, y = 0, z = 0, w = 1;
};
struct Transform {
    Vec3 pos;
    Vec3 vel;
    Quat rot;
};
double distance(const Vec3& a, const Vec3& b);
Vec3 lerp(const Vec3& a, const Vec3& b, double t);
Quat nlerp(Quat a, Quat b, double t);  // Sign-corrected, normalized.

enum class PacketType : std::uint8_t {
    Hello = 1,
    Auth = 2,
    State = 3,
    Input = 4,
    Ping = 5,
    Pong = 6,
    Bye = 7,
};

struct Packet {
    PacketType type = PacketType::State;
    std::uint64_t session_id = 0;
    std::uint32_t client_id = 0;
    std::uint64_t seq = 0;
    std::uint64_t tick = 0;
    std::int64_t send_time_ms = 0;
    Transform transform;
    std::uint32_t input_bits = 0;
};

inline constexpr std::size_t kWireHeaderBytes = 4 + 1 + 1 + 2 + 8 + 4 + 8 + 8 + 8;
inline constexpr std::size_t kWirePayloadBytes = 10 * 4 + 4;  // pos/vel/quat f32 + input
inline constexpr std::size_t kWireTagBytes = 32;
inline constexpr std::size_t kWirePacketBytes =
    kWireHeaderBytes + kWirePayloadBytes + kWireTagBytes;

std::vector<std::uint8_t> encode_packet(
    const Packet& p, const std::vector<std::uint8_t>& session_key);

enum class DecodeError {
    Ok,
    TooShort,
    BadMagic,
    BadVersion,
    UnknownType,
    WrongSession,
    BadTag,
    NonFinite,
};
const char* decode_error_name(DecodeError e);

struct DecodeResult {
    DecodeError error = DecodeError::TooShort;
    std::optional<Packet> packet;
    bool ok() const { return error == DecodeError::Ok && packet.has_value(); }
};
// Tag is verified (constant-time) before any field is trusted. If
// expected_session is set, a mismatch is rejected even with a valid tag
// under a different session's key material being replayed here.
DecodeResult decode_packet(const std::vector<std::uint8_t>& bytes,
                           const std::vector<std::uint8_t>& session_key,
                           std::optional<std::uint64_t> expected_session = std::nullopt);

// Sliding anti-replay window (64 sequences) per client.
class ReplayWindow {
public:
    // True if seq is new (and records it); false for duplicate/too-old.
    bool accept(std::uint64_t seq);
    void reset();
    std::uint64_t highest() const { return highest_; }

private:
    bool started_ = false;
    std::uint64_t highest_ = 0;
    std::uint64_t bitmap_ = 0;  // Bit i set => highest_-i seen.
};

// Authenticated receive path: decode + session + replay + clock-skew gates.
class AuthenticatedChannel {
public:
    AuthenticatedChannel(std::vector<std::uint8_t> session_key,
                         std::uint64_t session_id,
                         std::int64_t max_skew_ms = 5000);

    struct ReceiveResult {
        bool accepted = false;
        std::string reason;  // "ok", "bad_tag", "replay", "stale", ...
        std::optional<Packet> packet;
    };
    ReceiveResult receive(const std::vector<std::uint8_t>& bytes,
                          std::int64_t now_ms);

    std::uint64_t accepted() const { return accepted_; }
    std::uint64_t rejected() const { return rejected_; }
    const std::map<std::string, std::uint64_t>& rejections_by_reason() const {
        return rejections_;
    }

private:
    std::vector<std::uint8_t> key_;
    std::uint64_t session_id_;
    std::int64_t max_skew_ms_;
    std::map<std::uint32_t, ReplayWindow> replay_;
    std::uint64_t accepted_ = 0;
    std::uint64_t rejected_ = 0;
    std::map<std::string, std::uint64_t> rejections_;
};

// --- Interpolation -------------------------------------------------------

struct Snapshot {
    std::uint64_t tick = 0;
    double time_ms = 0;
    Transform transform;
};

enum class SampleMode { Empty, BeforeFirst, Interpolated, Extrapolated, Held };

struct Sample {
    Transform transform;
    SampleMode mode = SampleMode::Empty;
    std::uint64_t from_tick = 0;
    std::uint64_t to_tick = 0;
};

// Ordered snapshot buffer for one remote client. Out-of-order inserts are
// sorted; duplicate ticks are dropped; sampling renders at
// (now - interp_delay) upstream, extrapolates at most max_extrapolate_ms
// past the newest snapshot, then holds instead of drifting forever.
class SnapshotBuffer {
public:
    explicit SnapshotBuffer(std::size_t capacity = 120,
                            double max_extrapolate_ms = 250.0);
    bool insert(const Snapshot& s);  // False for duplicate tick.
    Sample sample(double render_time_ms) const;
    std::size_t size() const { return snapshots_.size(); }
    void clear() { snapshots_.clear(); }
    void prune_before(double time_ms);

private:
    std::size_t capacity_;
    double max_extrapolate_ms_;
    std::vector<Snapshot> snapshots_;  // Sorted by time_ms.
};

// --- Synthetic clients ---------------------------------------------------

struct SyntheticConfig {
    std::uint32_t clients = 3;
    std::int64_t duration_ms = 5000;
    double send_hz = 20.0;
    double render_hz = 60.0;
    double interp_delay_ms = 100.0;
    double loss_rate = 0.05;        // Deterministic seeded drops.
    double reorder_rate = 0.10;     // Deterministic seeded extra delay.
    std::uint64_t seed = 0xD15EA5Eull;
    std::uint32_t tamper_every_n = 0;  // >0: corrupt every nth packet's tag.
};

struct SyntheticResult {
    std::uint64_t packets_sent = 0;
    std::uint64_t packets_delivered = 0;
    std::uint64_t packets_lost = 0;
    std::uint64_t packets_rejected_auth = 0;
    std::uint64_t samples = 0;
    std::uint64_t interpolated_samples = 0;
    std::uint64_t extrapolated_samples = 0;
    std::uint64_t held_samples = 0;
    double mean_error_m = 0.0;  // vs ground truth at the rendered (delayed) time.
    double max_error_m = 0.0;
};

// Deterministic loopback simulation: synthetic clients skate analytic
// trajectories, send authenticated State packets through a seeded
// loss/reorder channel, and an observer interpolates remote clients.
// Classification: SYNTHETIC. No sockets, no real clients, no latency claim.
SyntheticResult run_synthetic_session(const SyntheticConfig& cfg);

}  // namespace div5::session
