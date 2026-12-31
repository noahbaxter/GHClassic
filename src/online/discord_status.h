#pragma once

// The game as a player's status on Discord, while its app is open on this
// computer and discord_status is on: the song played, or the menus. A thread
// of its own finds Discord, tells it, and tries again when it goes.

#include <string>

class PS2Runtime;
struct R5900Context;

namespace gh2::discord_status
{
    // The script command that names the song.
    void install();
    // The thread, once for the launch. Never in a hidden run but with
    // GHC_DISCORD_STATUS set, for tests.
    void start(bool hidden);
    // The screen GH2 went to. Game thread.
    void screen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const std::string &name);
}
