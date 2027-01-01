#include "div5/discord_presence.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <memory>

namespace div5::discord {

const char* connection_name(ConnectionState s) {
    switch (s) {
        case ConnectionState::Unknown: return "Unknown";
        case ConnectionState::Disconnected: return "Disconnected";
        case ConnectionState::Connecting: return "Connecting";
        case ConnectionState::Handshaking: return "Handshaking";
        case ConnectionState::Ready: return "Ready";
        case ConnectionState::Closed: return "Closed";
        case ConnectionState::Error: return "Error";
    }
    return "Unknown";
}
const char* activity_name(ActivityKind k) {
    switch (k) {
        case ActivityKind::Unknown: return "Unknown";
        case ActivityKind::Playing: return "Playing";
        case ActivityKind::Streaming: return "Streaming";
        case ActivityKind::Listening: return "Listening";
        case ActivityKind::Watching: return "Watching";
        case ActivityKind::Competing: return "Competing";
    }
    return "Unknown";
}

namespace {

// Minimal JSON parser: enough for Discord RPC payloads, strict about
// structure so malformed input parses to Unknown rather than half a state.
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;
    const Json* find(const std::string& key) const {
        if (type != Object) return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
};

struct Parser {
    const char* p;
    const char* end;
    bool ok = true;
    void ws() {
        while (p < end && std::isspace(static_cast<unsigned char>(*p))) ++p;
    }
    bool consume(char c) {
        ws();
        if (p < end && *p == c) { ++p; return true; }
        return false;
    }
    Json value(int depth = 0) {
        Json j;
        if (depth > 64) { ok = false; return j; }
        ws();
        if (p >= end) { ok = false; return j; }
        char c = *p;
        if (c == '{') {
            ++p;
            j.type = Json::Object;
            if (consume('}')) return j;
            while (ok) {
                Json key = value(depth + 1);
                if (!ok || key.type != Json::String) { ok = false; return j; }
                if (!consume(':')) { ok = false; return j; }
                j.obj[key.str] = value(depth + 1);
                if (consume('}')) break;
                if (!consume(',')) { ok = false; return j; }
            }
            return j;
        }
        if (c == '[') {
            ++p;
            j.type = Json::Array;
            if (consume(']')) return j;
            while (ok) {
                j.arr.push_back(value(depth + 1));
                if (consume(']')) break;
                if (!consume(',')) { ok = false; return j; }
            }
            return j;
        }
        if (c == '"') {
            ++p;
            j.type = Json::String;
            while (p < end && *p != '"') {
                if (*p == '\\' && p + 1 < end) {
                    ++p;
                    switch (*p) {
                        case 'n': j.str += '\n'; break;
                        case 't': j.str += '\t'; break;
                        case 'r': j.str += '\r'; break;
                        case 'b': j.str += '\b'; break;
                        case 'f': j.str += '\f'; break;
                        case 'u': {
                            if (p + 4 >= end) { ok = false; return j; }
                            unsigned code = 0;
                            for (int i = 1; i <= 4; ++i) {
                                char h = p[i];
                                code <<= 4;
                                if (h >= '0' && h <= '9') code += h - '0';
                                else if (h >= 'a' && h <= 'f') code += h - 'a' + 10;
                                else if (h >= 'A' && h <= 'F') code += h - 'A' + 10;
                                else { ok = false; return j; }
                            }
                            p += 4;
                            // Encode as UTF-8 (BMP only; surrogates become '?').
                            if (code < 0x80) {
                                j.str += static_cast<char>(code);
                            } else if (code < 0x800) {
                                j.str += static_cast<char>(0xC0 | (code >> 6));
                                j.str += static_cast<char>(0x80 | (code & 0x3F));
                            } else if (code >= 0xD800 && code <= 0xDFFF) {
                                j.str += '?';
                            } else {
                                j.str += static_cast<char>(0xE0 | (code >> 12));
                                j.str += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                                j.str += static_cast<char>(0x80 | (code & 0x3F));
                            }
                            break;
                        }
                        default: j.str += *p; break;
                    }
                    ++p;
                } else {
                    j.str += *p++;
                }
            }
            if (p >= end) { ok = false; return j; }
            ++p;  // closing quote
            return j;
        }
        if (c == 't' && end - p >= 4 && std::string(p, p + 4) == "true") {
            p += 4; j.type = Json::Bool; j.boolean = true; return j;
        }
        if (c == 'f' && end - p >= 5 && std::string(p, p + 5) == "false") {
            p += 5; j.type = Json::Bool; j.boolean = false; return j;
        }
        if (c == 'n' && end - p >= 4 && std::string(p, p + 4) == "null") {
            p += 4; j.type = Json::Null; return j;
        }
        // Number.
        const char* start = p;
        if (p < end && *p == '-') ++p;
        bool any = false;
        while (p < end && (std::isdigit(static_cast<unsigned char>(*p)) ||
                           *p == '.' || *p == 'e' || *p == 'E' || *p == '+' ||
                           *p == '-')) {
            if (std::isdigit(static_cast<unsigned char>(*p))) any = true;
            ++p;
        }
        if (!any) { ok = false; return j; }
        try {
            j.number = std::stod(std::string(start, p));
        } catch (...) {
            ok = false;
            return j;
        }
        j.type = Json::Number;
        return j;
    }
};

std::optional<std::string> opt_string(const Json* j, const char* key) {
    if (!j) return std::nullopt;
    const Json* v = j->find(key);
    if (!v || v->type != Json::String) return std::nullopt;
    return v->str;
}
std::optional<std::int64_t> opt_int(const Json* j, const char* key) {
    if (!j) return std::nullopt;
    const Json* v = j->find(key);
    if (!v || v->type != Json::Number) return std::nullopt;
    return static_cast<std::int64_t>(std::llround(v->number));
}

ActivityKind kind_from_type(std::optional<std::int64_t> type) {
    if (!type) return ActivityKind::Unknown;
    switch (*type) {
        case 0: return ActivityKind::Playing;
        case 1: return ActivityKind::Streaming;
        case 2: return ActivityKind::Listening;
        case 3: return ActivityKind::Watching;
        case 5: return ActivityKind::Competing;
        default: return ActivityKind::Unknown;  // Unknown stays unknown.
    }
}

Activity parse_activity(const Json* a) {
    Activity act;
    if (!a || a->type != Json::Object) return act;
    act.present = true;
    act.kind = kind_from_type(opt_int(a, "type"));
    act.name = opt_string(a, "name");
    act.details = opt_string(a, "details");
    act.state = opt_string(a, "state");
    act.application_id = opt_string(a, "application_id");
    if (const Json* ts = a->find("timestamps")) {
        act.start_timestamp = opt_int(ts, "start");
        act.end_timestamp = opt_int(ts, "end");
    }
    if (const Json* party = a->find("party")) {
        if (const Json* size = party->find("size");
            size && size->type == Json::Array && size->arr.size() >= 2 &&
            size->arr[0].type == Json::Number &&
            size->arr[1].type == Json::Number) {
            act.party_current =
                static_cast<std::int64_t>(std::llround(size->arr[0].number));
            act.party_max =
                static_cast<std::int64_t>(std::llround(size->arr[1].number));
        }
    }
    if (const Json* assets = a->find("assets")) {
        act.large_image = opt_string(assets, "large_image");
        act.small_image = opt_string(assets, "small_image");
    }
    return act;
}

}  // namespace

PresenceState parse_presence_payload(const std::string& json) {
    PresenceState out;  // Unknown/unrecognized until proven otherwise.
    Parser parser{json.data(), json.data() + json.size()};
    Json root = parser.value();
    parser.ws();
    if (!parser.ok || parser.p != parser.end || root.type != Json::Object)
        return out;

    out.raw_cmd = opt_string(&root, "cmd");
    out.raw_evt = opt_string(&root, "evt");
    const Json* data = root.find("data");
    const std::string cmd = out.raw_cmd.value_or("");
    const std::string evt = out.raw_evt.value_or("");

    if (evt == "ERROR" || cmd == "ERROR") {
        out.recognized = true;
        out.connection = ConnectionState::Error;
        out.error_code = opt_int(data, "code");
        out.error_message = opt_string(data, "message");
        return out;
    }
    if (cmd == "DISPATCH" && evt == "READY") {
        out.recognized = true;
        out.connection = ConnectionState::Ready;
        if (data) {
            if (const Json* user = data->find("user")) {
                out.user_id = opt_string(user, "id");
                out.username = opt_string(user, "username");
            }
        }
        return out;
    }
    if (cmd == "SET_ACTIVITY") {
        out.recognized = true;
        // A SET_ACTIVITY echo proves the pipe is up, not what screen any
        // game is on. Connection is Ready only if an activity object or an
        // explicit null activity came back; otherwise stay Unknown.
        const Json* act = data ? data->find("activity") : nullptr;
        if (act && act->type == Json::Object) {
            out.activity = parse_activity(act);
            out.connection = ConnectionState::Ready;
        } else if (act && act->type == Json::Null) {
            out.activity.present = false;
            out.connection = ConnectionState::Ready;
        }
        return out;
    }
    if (cmd == "DISPATCH" && (evt == "ACTIVITY_JOIN" ||
                              evt == "ACTIVITY_SPECTATE" ||
                              evt == "ACTIVITY_JOIN_REQUEST")) {
        out.recognized = true;
        out.connection = ConnectionState::Ready;
        if (data) out.activity = parse_activity(data->find("activity"));
        return out;
    }
    // Unrecognized cmd/evt: unknown stays unknown.
    return out;
}

IpcOpcode opcode_from_u32(std::uint32_t v) {
    switch (v) {
        case 0: return IpcOpcode::Handshake;
        case 1: return IpcOpcode::Frame;
        case 2: return IpcOpcode::Close;
        case 3: return IpcOpcode::Ping;
        case 4: return IpcOpcode::Pong;
        default: return IpcOpcode::Unknown;
    }
}

std::vector<std::uint8_t> encode_ipc_frame(IpcOpcode op,
                                           const std::string& payload) {
    std::vector<std::uint8_t> b;
    auto put32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back((v >> (i * 8)) & 0xFF);
    };
    put32(static_cast<std::uint32_t>(op));
    put32(static_cast<std::uint32_t>(payload.size()));
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}

std::optional<IpcFrame> decode_ipc_frame(const std::vector<std::uint8_t>& bytes,
                                         std::size_t offset) {
    if (offset + 8 > bytes.size()) return std::nullopt;
    auto get32 = [&](std::size_t at) {
        std::uint32_t v = 0;
        for (int i = 3; i >= 0; --i) v = (v << 8) | bytes[at + i];
        return v;
    };
    std::uint32_t raw_op = get32(offset);
    std::uint32_t len = get32(offset + 4);
    if (len > 1024 * 1024) return std::nullopt;
    if (offset + 8 + len > bytes.size()) return std::nullopt;
    IpcFrame f;
    f.raw_opcode = raw_op;
    f.opcode = opcode_from_u32(raw_op);
    f.payload.assign(reinterpret_cast<const char*>(bytes.data() + offset + 8),
                     len);
    f.bytes_consumed = 8 + len;
    return f;
}

PresenceTracker::PresenceTracker(ReconnectPolicy policy) : policy_(policy) {}

std::int64_t PresenceTracker::reconnect_delay_ms(std::uint32_t attempt) const {
    std::int64_t delay = policy_.base_delay_ms;
    for (std::uint32_t i = 0; i < attempt && delay < policy_.max_delay_ms; ++i)
        delay = std::min(delay * 2, policy_.max_delay_ms);
    // Deterministic jitter in [0, delay/4], seeded per attempt.
    std::uint64_t h = policy_.jitter_seed ^ (0x9E3779B97F4A7C15ull *
                                             (attempt + 1));
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    std::int64_t jitter = delay > 4
        ? static_cast<std::int64_t>(h % static_cast<std::uint64_t>(delay / 4))
        : 0;
    return std::min(delay + jitter, policy_.max_delay_ms + policy_.max_delay_ms / 4);
}

PresenceState PresenceTracker::apply_payload(const std::string& json,
                                             std::int64_t /*now_ms*/) {
    PresenceState parsed = parse_presence_payload(json);
    last_recognized_ = parsed.recognized;
    if (!parsed.recognized) {
        // Unknown stays unknown: never promote, never invent activity.
        if (state_.connection == ConnectionState::Unknown)
            state_.connection = ConnectionState::Unknown;
        return parsed;
    }
    if (parsed.connection == ConnectionState::Ready) {
        attempts_ = 0;
        next_reconnect_at_.reset();
    }
    // Preserve identity/activity fields the new payload does not carry.
    if (!parsed.user_id) parsed.user_id = state_.user_id;
    if (!parsed.username) parsed.username = state_.username;
    if (!parsed.activity.present && state_.activity.present &&
        parsed.raw_cmd && *parsed.raw_cmd == "DISPATCH")
        parsed.activity = state_.activity;
    state_ = parsed;
    return parsed;
}

void PresenceTracker::mark_connecting(std::int64_t /*now_ms*/) {
    state_.connection = ConnectionState::Connecting;
    next_reconnect_at_.reset();
}
void PresenceTracker::mark_handshaking(std::int64_t /*now_ms*/) {
    state_.connection = ConnectionState::Handshaking;
}
void PresenceTracker::mark_disconnected(std::int64_t now_ms) {
    state_.connection = ConnectionState::Disconnected;
    state_.activity = Activity{};  // Presence is gone; do not keep showing it.
    if (policy_.max_attempts == 0 || attempts_ < policy_.max_attempts) {
        next_reconnect_at_ = now_ms + reconnect_delay_ms(attempts_);
        attempts_++;
    } else {
        next_reconnect_at_.reset();
    }
}
void PresenceTracker::mark_closed(std::int64_t /*now_ms*/) {
    state_.connection = ConnectionState::Closed;
    state_.activity = Activity{};
    next_reconnect_at_.reset();
}
bool PresenceTracker::should_reconnect(std::int64_t now_ms) const {
    return state_.connection == ConnectionState::Disconnected &&
           next_reconnect_at_ && now_ms >= *next_reconnect_at_;
}

}  // namespace div5::discord
