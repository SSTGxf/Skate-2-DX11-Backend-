#pragma once
// Discord IPC feed: byte-stream framing into the Phase I presence
// tracker. Unknown stays unknown end to end: an unknown opcode, an
// unrecognized cmd/evt, or malformed JSON never promotes the
// connection state and never becomes benchmark evidence. No Discord
// client or pipe is contacted; feeds in tests/tools are synthetic.
#include <cstdint>
#include <string>
#include <vector>

#include "div5/discord_presence.hpp"

namespace div5::discord_ipc {

struct FeedStats {
    std::uint64_t frames_decoded = 0;
    std::uint64_t unknown_opcode_frames = 0;
    std::uint64_t unrecognized_payloads = 0;
    std::uint64_t handshake_frames = 0;
    std::uint64_t ping_frames = 0;
    std::uint64_t pong_frames = 0;
    std::uint64_t close_frames = 0;
    std::size_t buffered_bytes = 0;  // Incomplete trailing frame bytes.
};

class IpcFeed {
public:
    explicit IpcFeed(discord::ReconnectPolicy policy = {});

    // Feed raw IPC bytes (may split frames across calls). Complete
    // frames are dispatched; an incomplete tail is buffered, not
    // guessed. Returns stats after this feed.
    FeedStats feed(const std::vector<std::uint8_t>& bytes,
                   std::int64_t now_ms);
    FeedStats feed(const std::string& bytes, std::int64_t now_ms);

    const discord::PresenceState& presence() const {
        return tracker_.state();
    }
    discord::ConnectionState connection() const {
        return tracker_.connection();
    }
    const FeedStats& stats() const { return stats_; }
    // Presence, known or unknown, is never benchmark evidence.
    bool benchmark_evidence() const { return false; }

private:
    discord::PresenceTracker tracker_;
    std::vector<std::uint8_t> buffer_;
    FeedStats stats_;
};

// Synthetic IPC byte streams for tools/tests. The "unknown" stream is
// an unknown opcode plus an unrecognized cmd: both must stay Unknown.
std::vector<std::uint8_t> synthetic_ipc_stream(const std::string& kind);

}  // namespace div5::discord_ipc
