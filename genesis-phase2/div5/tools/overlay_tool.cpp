// Division V overlay tool (Genesis Phase II). Reads overlay-state
// JSON lines (from div5_backend) on stdin and renders the last one as
// a text overlay, optionally with a synthetic Discord IPC feed.
// Unknown Discord state stays Unknown; presence is never benchmark
// evidence. No Discord client or pipe is contacted.
//
// Usage: div5_backend | div5_overlay [--discord ready|unknown|close|none]
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

#include "div5/discord_ipc.hpp"
#include "div5/overlay.hpp"

int main(int argc, char** argv) {
    std::string discord_kind = "none";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--discord") == 0)
            discord_kind = argv[i + 1];
        else {
            std::fprintf(stderr, "error: unknown argument %s\n", argv[i]);
            return 2;
        }
    }

    std::string line, last;
    while (std::getline(std::cin, line))
        if (!line.empty()) last = line;
    div5::overlay::OverlayState state = div5::overlay::from_json(last);

    div5::discord_ipc::IpcFeed feed;
    const div5::discord::PresenceState* presence = nullptr;
    if (discord_kind != "none") {
        auto stream = div5::discord_ipc::synthetic_ipc_stream(discord_kind);
        auto stats = feed.feed(stream, 0);
        presence = &feed.presence();
        std::fprintf(stderr,
                     "discord ipc [SYNTHETIC]: frames=%llu unknown_opcode="
                     "%llu unrecognized=%llu connection=%s "
                     "benchmark_evidence=no\n",
                     (unsigned long long)stats.frames_decoded,
                     (unsigned long long)stats.unknown_opcode_frames,
                     (unsigned long long)stats.unrecognized_payloads,
                     div5::discord::connection_name(feed.connection()));
    }
    std::printf("%s",
                div5::overlay::render_text_overlay(state, presence).c_str());
    return state.valid ? 0 : 1;
}
