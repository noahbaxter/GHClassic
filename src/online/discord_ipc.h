#pragma once

// The Discord app on this computer, over the local socket (a named pipe on
// Windows) it takes a game's status on: frames of an opcode and a length, 32
// bits each, then JSON. Only the application's id is given, no account.
// https://docs.discord.com/developers/topics/rpc
//
// Nothing here waits: run it off the game's thread all the same.

#include <cstdint>
#include <string>

namespace gh2::online
{
    class DiscordIpc
    {
    public:
        DiscordIpc() = default;
        ~DiscordIpc() { close(); }
        DiscordIpc(const DiscordIpc &) = delete;
        DiscordIpc &operator=(const DiscordIpc &) = delete;

        // The first Discord that answers, greeted as application `id`. False
        // with none running.
        bool open(const std::string &id);
        // What Discord sent: its greeting back makes ready() so, its pings
        // are answered. False once it has gone, the connection closed.
        bool poll();
        bool ready() const { return m_ready; }
        // The status shown, `activity` a JSON object, or "null" for none. It
        // goes by itself when the connection closes.
        bool show(const std::string &activity);
        void close();

    private:
        bool write(uint32_t opcode, const std::string &json);
        // Up to `most` bytes there now, 0 for none, -1 with Discord gone.
        int read(char *to, int most);

        intptr_t m_pipe = -1;
        bool m_ready = false;
        uint32_t m_nonce = 0;
        std::string m_in;
    };

    // Text of the game's (Latin-1) as a JSON string, its quotes with it.
    std::string jsonString(const std::string &latin1);
}
