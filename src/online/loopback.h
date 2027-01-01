#pragma once

// Where the browser brings a finished sign-in back: a port of this computer's
// own, which no other can reach. A sign-in link opened anywhere else leads
// that computer's browser to that computer, so whoever made it gets nothing.

#include <cstdint>
#include <optional>
#include <string>

namespace gh2::online
{
    class Loopback
    {
    public:
        Loopback(); // listening on 127.0.0.1, any free port
        ~Loopback();
        Loopback(const Loopback &) = delete;
        Loopback &operator=(const Loopback &) = delete;

        int port() const { return m_port; } // 0 where it could not

        // What the browser brought to /signed-in within `ms`: the claim, empty
        // for a sign-in refused, none if it has not come. The browser goes on
        // to `page`, or to `page`?error=1.
        std::optional<std::string> wait(int ms, const std::string &page);

    private:
        intptr_t m_socket = -1;
        int m_port = 0;
    };
}
