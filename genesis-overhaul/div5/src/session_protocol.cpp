#include "div5/session_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>

#include "div5/crypto.hpp"

namespace div5::session {

double distance(const Vec3& a, const Vec3& b) {
    double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
Vec3 lerp(const Vec3& a, const Vec3& b, double t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t};
}
Quat nlerp(Quat a, Quat b, double t) {
    double dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0) b = {-b.x, -b.y, -b.z, -b.w};
    Quat q{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
           a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t};
    double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n <= 0) return {0, 0, 0, 1};
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}

namespace {

void put_u16(std::vector<std::uint8_t>& b, std::uint16_t v) {
    b.push_back(v & 0xFF);
    b.push_back((v >> 8) & 0xFF);
}
void put_u32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back((v >> (i * 8)) & 0xFF);
}
void put_u64(std::vector<std::uint8_t>& b, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back((v >> (i * 8)) & 0xFF);
}
void put_f32(std::vector<std::uint8_t>& b, double v) {
    float f = static_cast<float>(v);
    std::uint32_t bits;
    std::memcpy(&bits, &f, 4);
    put_u32(b, bits);
}
std::uint16_t get_u16(const std::uint8_t* p) {
    return std::uint16_t(p[0]) | (std::uint16_t(p[1]) << 8);
}
std::uint32_t get_u32(const std::uint8_t* p) {
    std::uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
std::uint64_t get_u64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
double get_f32(const std::uint8_t* p) {
    std::uint32_t bits = get_u32(p);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

bool finite_transform(const Transform& t) {
    const double vals[] = {t.pos.x, t.pos.y, t.pos.z, t.vel.x, t.vel.y,
                           t.vel.z, t.rot.x, t.rot.y, t.rot.z, t.rot.w};
    for (double v : vals)
        if (!std::isfinite(v)) return false;
    return true;
}

}  // namespace

std::vector<std::uint8_t> encode_packet(
    const Packet& p, const std::vector<std::uint8_t>& session_key) {
    std::vector<std::uint8_t> b;
    b.reserve(kWirePacketBytes);
    b.insert(b.end(), {'D', '5', 'P', 'S'});
    b.push_back(1);  // version
    b.push_back(static_cast<std::uint8_t>(p.type));
    put_u16(b, 0);   // reserved
    put_u64(b, p.session_id);
    put_u32(b, p.client_id);
    put_u64(b, p.seq);
    put_u64(b, p.tick);
    put_u64(b, static_cast<std::uint64_t>(p.send_time_ms));
    put_f32(b, p.transform.pos.x);
    put_f32(b, p.transform.pos.y);
    put_f32(b, p.transform.pos.z);
    put_f32(b, p.transform.vel.x);
    put_f32(b, p.transform.vel.y);
    put_f32(b, p.transform.vel.z);
    put_f32(b, p.transform.rot.x);
    put_f32(b, p.transform.rot.y);
    put_f32(b, p.transform.rot.z);
    put_f32(b, p.transform.rot.w);
    put_u32(b, p.input_bits);
    crypto::Digest tag = crypto::hmac_sha256(session_key, b);
    b.insert(b.end(), tag.begin(), tag.end());
    return b;
}

const char* decode_error_name(DecodeError e) {
    switch (e) {
        case DecodeError::Ok: return "ok";
        case DecodeError::TooShort: return "too_short";
        case DecodeError::BadMagic: return "bad_magic";
        case DecodeError::BadVersion: return "bad_version";
        case DecodeError::UnknownType: return "unknown_type";
        case DecodeError::WrongSession: return "wrong_session";
        case DecodeError::BadTag: return "bad_tag";
        case DecodeError::NonFinite: return "non_finite";
    }
    return "unknown";
}

DecodeResult decode_packet(const std::vector<std::uint8_t>& bytes,
                           const std::vector<std::uint8_t>& session_key,
                           std::optional<std::uint64_t> expected_session) {
    DecodeResult r;
    if (bytes.size() != kWirePacketBytes) {
        r.error = DecodeError::TooShort;
        return r;
    }
    if (std::memcmp(bytes.data(), "D5PS", 4) != 0) {
        r.error = DecodeError::BadMagic;
        return r;
    }
    if (bytes[4] != 1) {
        r.error = DecodeError::BadVersion;
        return r;
    }
    // Verify authentication before trusting any field beyond magic/version.
    std::size_t signed_len = bytes.size() - kWireTagBytes;
    crypto::Digest tag =
        crypto::hmac_sha256(session_key, bytes.data(), signed_len);
    if (!crypto::constant_time_equal(tag.data(), bytes.data() + signed_len,
                                     kWireTagBytes)) {
        r.error = DecodeError::BadTag;
        return r;
    }
    Packet p;
    auto type = bytes[5];
    if (type < 1 || type > 7) {
        r.error = DecodeError::UnknownType;
        return r;
    }
    p.type = static_cast<PacketType>(type);
    const std::uint8_t* q = bytes.data() + 8;
    p.session_id = get_u64(q); q += 8;
    p.client_id = get_u32(q); q += 4;
    p.seq = get_u64(q); q += 8;
    p.tick = get_u64(q); q += 8;
    p.send_time_ms = static_cast<std::int64_t>(get_u64(q)); q += 8;
    (void)get_u16(bytes.data() + 6);  // reserved, must be ignored
    if (expected_session && p.session_id != *expected_session) {
        r.error = DecodeError::WrongSession;
        return r;
    }
    p.transform.pos = {get_f32(q), get_f32(q + 4), get_f32(q + 8)}; q += 12;
    p.transform.vel = {get_f32(q), get_f32(q + 4), get_f32(q + 8)}; q += 12;
    p.transform.rot = {get_f32(q), get_f32(q + 4), get_f32(q + 8),
                       get_f32(q + 12)};
    q += 16;
    p.input_bits = get_u32(q);
    if (!finite_transform(p.transform)) {
        r.error = DecodeError::NonFinite;
        return r;
    }
    r.error = DecodeError::Ok;
    r.packet = p;
    return r;
}

bool ReplayWindow::accept(std::uint64_t seq) {
    if (!started_) {
        started_ = true;
        highest_ = seq;
        bitmap_ = 1;
        return true;
    }
    if (seq > highest_) {
        std::uint64_t shift = seq - highest_;
        bitmap_ = shift >= 64 ? 0 : (bitmap_ << shift);
        bitmap_ |= 1;
        highest_ = seq;
        return true;
    }
    std::uint64_t behind = highest_ - seq;
    if (behind >= 64) return false;
    std::uint64_t bit = 1ull << behind;
    if (bitmap_ & bit) return false;
    bitmap_ |= bit;
    return true;
}
void ReplayWindow::reset() { *this = ReplayWindow(); }

AuthenticatedChannel::AuthenticatedChannel(
    std::vector<std::uint8_t> session_key, std::uint64_t session_id,
    std::int64_t max_skew_ms)
    : key_(std::move(session_key)),
      session_id_(session_id),
      max_skew_ms_(max_skew_ms) {}

AuthenticatedChannel::ReceiveResult AuthenticatedChannel::receive(
    const std::vector<std::uint8_t>& bytes, std::int64_t now_ms) {
    ReceiveResult r;
    DecodeResult d = decode_packet(bytes, key_, session_id_);
    if (!d.ok()) {
        r.reason = decode_error_name(d.error);
        rejected_++;
        rejections_[r.reason]++;
        return r;
    }
    std::int64_t skew = now_ms - d.packet->send_time_ms;
    if (skew > max_skew_ms_ || skew < -max_skew_ms_) {
        r.reason = skew > 0 ? "stale" : "future";
        rejected_++;
        rejections_[r.reason]++;
        return r;
    }
    if (!replay_[d.packet->client_id].accept(d.packet->seq)) {
        r.reason = "replay";
        rejected_++;
        rejections_[r.reason]++;
        return r;
    }
    r.accepted = true;
    r.reason = "ok";
    r.packet = d.packet;
    accepted_++;
    return r;
}

SnapshotBuffer::SnapshotBuffer(std::size_t capacity,
                               double max_extrapolate_ms)
    : capacity_(capacity ? capacity : 1),
      max_extrapolate_ms_(max_extrapolate_ms) {}

bool SnapshotBuffer::insert(const Snapshot& s) {
    for (const auto& e : snapshots_)
        if (e.tick == s.tick) return false;
    auto it = std::lower_bound(
        snapshots_.begin(), snapshots_.end(), s.time_ms,
        [](const Snapshot& e, double t) { return e.time_ms < t; });
    snapshots_.insert(it, s);
    while (snapshots_.size() > capacity_) snapshots_.erase(snapshots_.begin());
    return true;
}

void SnapshotBuffer::prune_before(double time_ms) {
    // Keep one snapshot at/before the cutoff as an interpolation anchor.
    while (snapshots_.size() > 1 && snapshots_[1].time_ms < time_ms)
        snapshots_.erase(snapshots_.begin());
}

Sample SnapshotBuffer::sample(double render_time_ms) const {
    Sample out;
    if (snapshots_.empty()) return out;
    const Snapshot& first = snapshots_.front();
    const Snapshot& last = snapshots_.back();
    if (render_time_ms <= first.time_ms) {
        out.transform = first.transform;
        out.mode = render_time_ms == first.time_ms ? SampleMode::Interpolated
                                                   : SampleMode::BeforeFirst;
        out.from_tick = out.to_tick = first.tick;
        return out;
    }
    if (render_time_ms >= last.time_ms) {
        double ahead = render_time_ms - last.time_ms;
        out.from_tick = out.to_tick = last.tick;
        if (ahead <= 0) {
            out.transform = last.transform;
            out.mode = SampleMode::Interpolated;
        } else if (ahead <= max_extrapolate_ms_) {
            out.transform = last.transform;
            double dt = ahead / 1000.0;
            out.transform.pos.x += last.transform.vel.x * dt;
            out.transform.pos.y += last.transform.vel.y * dt;
            out.transform.pos.z += last.transform.vel.z * dt;
            out.mode = SampleMode::Extrapolated;
        } else {
            // Hold at the extrapolation cap; never drift unbounded.
            out.transform = last.transform;
            double dt = max_extrapolate_ms_ / 1000.0;
            out.transform.pos.x += last.transform.vel.x * dt;
            out.transform.pos.y += last.transform.vel.y * dt;
            out.transform.pos.z += last.transform.vel.z * dt;
            out.mode = SampleMode::Held;
        }
        return out;
    }
    for (std::size_t i = 1; i < snapshots_.size(); ++i) {
        if (render_time_ms <= snapshots_[i].time_ms) {
            const Snapshot& a = snapshots_[i - 1];
            const Snapshot& b = snapshots_[i];
            double span = b.time_ms - a.time_ms;
            double t = span > 0 ? (render_time_ms - a.time_ms) / span : 0;
            out.transform.pos = lerp(a.transform.pos, b.transform.pos, t);
            out.transform.vel = lerp(a.transform.vel, b.transform.vel, t);
            out.transform.rot = nlerp(a.transform.rot, b.transform.rot, t);
            out.mode = SampleMode::Interpolated;
            out.from_tick = a.tick;
            out.to_tick = b.tick;
            return out;
        }
    }
    out.transform = last.transform;
    out.mode = SampleMode::Held;
    return out;
}

namespace {

// Deterministic LCG so synthetic runs are reproducible offline.
struct Rng {
    std::uint64_t s;
    double next_unit() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>((s >> 11) & ((1ull << 53) - 1)) /
               static_cast<double>(1ull << 53);
    }
};

// Analytic ground-truth trajectory per synthetic client (circle + bob).
Transform truth(std::uint32_t client, double t_ms) {
    double t = t_ms / 1000.0;
    double phase = client * 2.1;
    double radius = 8.0 + client * 2.0;
    double speed = 0.55 + client * 0.07;
    double a = phase + speed * t;
    Transform tr;
    tr.pos = {radius * std::cos(a), 0.3 * std::sin(2.0 * t + phase),
              radius * std::sin(a)};
    tr.vel = {-radius * speed * std::sin(a), 0.6 * std::cos(2.0 * t + phase),
              radius * speed * std::cos(a)};
    double yaw = -a;
    tr.rot = {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
    return tr;
}

}  // namespace

SyntheticResult run_synthetic_session(const SyntheticConfig& cfg) {
    SyntheticResult res;
    std::vector<std::uint8_t> key = {'d','i','v','5','-','s','y','n','t','h',
                                     'e','t','i','c','-','k','e','y'};
    const std::uint64_t session_id = 0x5E5510ull;
    AuthenticatedChannel channel(key, session_id, /*max_skew_ms=*/10000);
    std::map<std::uint32_t, SnapshotBuffer> buffers;
    Rng rng{cfg.seed ? cfg.seed : 1};

    struct InFlight {
        std::int64_t deliver_ms;
        std::uint64_t order;
        std::vector<std::uint8_t> bytes;
        bool operator<(const InFlight& o) const {
            // Reverse for min-heap via priority_queue.
            if (deliver_ms != o.deliver_ms) return deliver_ms > o.deliver_ms;
            return order > o.order;
        }
    };
    std::priority_queue<InFlight> flight;
    std::uint64_t order = 0;
    std::uint64_t packet_counter = 0;

    double send_period = 1000.0 / cfg.send_hz;
    double render_period = 1000.0 / cfg.render_hz;
    std::map<std::uint32_t, std::uint64_t> seq;
    double error_sum = 0.0;

    auto deliver_due = [&](std::int64_t now_ms) {
        while (!flight.empty() && flight.top().deliver_ms <= now_ms) {
            InFlight f = flight.top();
            flight.pop();
            auto r = channel.receive(f.bytes, now_ms);
            if (r.accepted && r.packet->type == PacketType::State) {
                res.packets_delivered++;
                buffers[r.packet->client_id].insert(Snapshot{
                    r.packet->tick,
                    static_cast<double>(r.packet->send_time_ms),
                    r.packet->transform});
            } else if (!r.accepted) {
                res.packets_rejected_auth++;
            }
        }
    };

    double next_send = 0.0;
    for (double now = 0; now <= cfg.duration_ms; now += render_period) {
        std::int64_t now_ms = static_cast<std::int64_t>(std::llround(now));
        while (next_send <= now) {
            std::int64_t send_ms =
                static_cast<std::int64_t>(std::llround(next_send));
            for (std::uint32_t c = 0; c < cfg.clients; ++c) {
                Packet pkt;
                pkt.type = PacketType::State;
                pkt.session_id = session_id;
                pkt.client_id = c;
                pkt.seq = ++seq[c];
                pkt.tick = seq[c];
                pkt.send_time_ms = send_ms;
                pkt.transform = truth(c, next_send);
                pkt.input_bits = 0;
                res.packets_sent++;
                packet_counter++;
                if (rng.next_unit() < cfg.loss_rate) {
                    res.packets_lost++;
                    continue;
                }
                auto bytes = encode_packet(pkt, key);
                if (cfg.tamper_every_n &&
                    packet_counter % cfg.tamper_every_n == 0) {
                    bytes[bytes.size() - 1] ^= 0xFF;  // Corrupt the tag.
                }
                std::int64_t delay = 20;  // Base one-way synthetic delay.
                if (rng.next_unit() < cfg.reorder_rate) delay += 90;
                flight.push(InFlight{send_ms + delay, order++, bytes});
            }
            next_send += send_period;
        }
        deliver_due(now_ms);
        // Sample remote clients (everyone except observer client 0) at the
        // delayed render time, after a warmup so buffers have history.
        if (now_ms < 500) continue;
        double render_t = now - cfg.interp_delay_ms;
        for (std::uint32_t c = 1; c < cfg.clients; ++c) {
            auto it = buffers.find(c);
            if (it == buffers.end() || it->second.size() < 2) continue;
            Sample s = it->second.sample(render_t);
            double err = distance(s.transform.pos, truth(c, render_t).pos);
            error_sum += err;
            res.max_error_m = std::max(res.max_error_m, err);
            res.samples++;
            if (s.mode == SampleMode::Interpolated) res.interpolated_samples++;
            else if (s.mode == SampleMode::Extrapolated)
                res.extrapolated_samples++;
            else if (s.mode == SampleMode::Held) res.held_samples++;
            it->second.prune_before(render_t - 1000.0);
        }
    }
    // Drain anything still in flight so delivered/rejected counts settle.
    deliver_due(cfg.duration_ms + 500);
    if (res.samples) res.mean_error_m = error_sum / res.samples;
    return res;
}

}  // namespace div5::session
