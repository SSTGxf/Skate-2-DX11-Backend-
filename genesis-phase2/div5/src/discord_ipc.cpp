#include "div5/discord_ipc.hpp"

namespace div5::discord_ipc {
namespace {

std::vector<std::uint8_t> raw_frame(std::uint32_t opcode,
                                    const std::string& payload) {
    std::vector<std::uint8_t> b;
    auto put32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            b.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF));
    };
    put32(opcode);
    put32(static_cast<std::uint32_t>(payload.size()));
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}

void append(std::vector<std::uint8_t>& dst,
            const std::vector<std::uint8_t>& src) {
    dst.insert(dst.end(), src.begin(), src.end());
}

}  // namespace

IpcFeed::IpcFeed(discord::ReconnectPolicy policy) : tracker_(policy) {}

FeedStats IpcFeed::feed(const std::string& bytes, std::int64_t now_ms) {
    return feed(std::vector<std::uint8_t>(bytes.begin(), bytes.end()),
                now_ms);
}

FeedStats IpcFeed::feed(const std::vector<std::uint8_t>& bytes,
                        std::int64_t now_ms) {
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    std::size_t offset = 0;
    while (auto frame = discord::decode_ipc_frame(buffer_, offset)) {
        offset += frame->bytes_consumed;
        stats_.frames_decoded++;
        switch (frame->opcode) {
            case discord::IpcOpcode::Handshake:
                stats_.handshake_frames++;
                tracker_.mark_handshaking(now_ms);
                break;
            case discord::IpcOpcode::Frame: {
                discord::PresenceState parsed =
                    tracker_.apply_payload(frame->payload, now_ms);
                if (!parsed.recognized) stats_.unrecognized_payloads++;
                break;
            }
            case discord::IpcOpcode::Close:
                stats_.close_frames++;
                tracker_.mark_closed(now_ms);
                break;
            case discord::IpcOpcode::Ping:
                stats_.ping_frames++;  // No state change.
                break;
            case discord::IpcOpcode::Pong:
                stats_.pong_frames++;  // No state change.
                break;
            case discord::IpcOpcode::Unknown:
                // Unknown stays unknown: counted, never promoted.
                stats_.unknown_opcode_frames++;
                break;
        }
    }
    buffer_.erase(buffer_.begin(),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(offset));
    stats_.buffered_bytes = buffer_.size();
    return stats_;
}

std::vector<std::uint8_t> synthetic_ipc_stream(const std::string& kind) {
    std::vector<std::uint8_t> out;
    if (kind == "ready") {
        append(out, discord::encode_ipc_frame(
                        discord::IpcOpcode::Handshake,
                        R"({"v":1,"client_id":"synthetic"})"));
        append(out, discord::encode_ipc_frame(
                        discord::IpcOpcode::Frame,
                        R"({"cmd":"DISPATCH","evt":"READY","data":{"user":{"id":"0","username":"synthetic"}}})"));
        append(out, discord::encode_ipc_frame(
                        discord::IpcOpcode::Frame,
                        R"({"cmd":"SET_ACTIVITY","data":{"activity":{"type":0,"name":"Skate","details":"Free skate"}}})"));
    } else if (kind == "unknown") {
        append(out, raw_frame(99, R"({"cmd":"FUTURE_CMD"})"));
        append(out, discord::encode_ipc_frame(
                        discord::IpcOpcode::Frame,
                        R"({"cmd":"FUTURE_CMD","data":{}})"));
        append(out, discord::encode_ipc_frame(discord::IpcOpcode::Frame,
                                              "not json"));
    } else if (kind == "close") {
        append(out, discord::encode_ipc_frame(discord::IpcOpcode::Close,
                                              R"({"code":1000})"));
    }
    // Any other kind is an empty stream: no feed, connection Unknown.
    return out;
}

}  // namespace div5::discord_ipc
