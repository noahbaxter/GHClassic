#include "online/discord_ipc.h"

#include "online/json.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace gh2::online
{
    namespace
    {
        enum Opcode : uint32_t
        {
            kHandshake = 0,
            kFrame = 1,
            kClose = 2,
            kPing = 3,
            kPong = 4,
        };
        constexpr int kPipes = 10; // discord-ipc-0 to 9, one a running Discord
        constexpr uint32_t kMostFrame = 1u << 20;

#ifdef _WIN32
        HANDLE handle(intptr_t pipe) { return reinterpret_cast<HANDLE>(pipe); }

        intptr_t connectTo(int n)
        {
            const std::string name = "\\\\.\\pipe\\discord-ipc-" + std::to_string(n);
            const HANDLE pipe = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            return pipe == INVALID_HANDLE_VALUE ? -1 : reinterpret_cast<intptr_t>(pipe);
        }

        uint32_t processId() { return GetCurrentProcessId(); }
#else
        // Where Discord keeps its socket, and its Flatpak and Snap theirs.
        std::vector<std::string> folders()
        {
            std::string base = "/tmp";
            for (const char *name : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"})
                if (const char *folder = std::getenv(name); folder && *folder)
                {
                    base = folder;
                    break;
                }
            if (base.back() != '/')
                base += '/';
            return {base, base + "app/com.discordapp.Discord/", base + "snap.discord/"};
        }

        intptr_t connectTo(int n)
        {
            for (const std::string &folder : folders())
            {
                const std::string path = folder + "discord-ipc-" + std::to_string(n);
                sockaddr_un to{};
                to.sun_family = AF_UNIX;
                if (path.size() >= sizeof to.sun_path)
                    continue;
                std::memcpy(to.sun_path, path.c_str(), path.size() + 1u);
                const int s = socket(AF_UNIX, SOCK_STREAM, 0);
                if (s < 0)
                    return -1;
#ifdef SO_NOSIGPIPE
                const int on = 1;
                setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
                fcntl(s, F_SETFD, FD_CLOEXEC);
                fcntl(s, F_SETFL, O_NONBLOCK);
                if (connect(s, reinterpret_cast<const sockaddr *>(&to), sizeof to) == 0)
                    return s;
                ::close(s);
            }
            return -1;
        }

        uint32_t processId() { return static_cast<uint32_t>(getpid()); }
#endif

        void append32(std::string &to, uint32_t value)
        {
            for (int shift = 0; shift < 32; shift += 8)
                to += static_cast<char>((value >> shift) & 0xffu);
        }

        uint32_t read32(const std::string &from, size_t at)
        {
            uint32_t value = 0u;
            for (size_t i = 0; i < 4u; ++i)
                value |= static_cast<uint32_t>(static_cast<unsigned char>(from[at + i])) << (8u * i);
            return value;
        }
    }

    bool DiscordIpc::open(const std::string &id)
    {
        close();
        for (int n = 0; n < kPipes && m_pipe == -1; ++n)
            m_pipe = connectTo(n);
        return m_pipe != -1 && write(kHandshake, "{\"v\":1,\"client_id\":" + jsonString(id) + "}");
    }

    void DiscordIpc::close()
    {
        if (m_pipe != -1)
#ifdef _WIN32
            CloseHandle(handle(m_pipe));
#else
            ::close(static_cast<int>(m_pipe));
#endif
        m_pipe = -1;
        m_ready = false;
        m_in.clear();
    }

    int DiscordIpc::read(char *to, int most)
    {
#ifdef _WIN32
        DWORD there = 0, got = 0;
        if (!PeekNamedPipe(handle(m_pipe), nullptr, 0, nullptr, &there, nullptr))
            return -1;
        if (there == 0)
            return 0;
        return ReadFile(handle(m_pipe), to, there < static_cast<DWORD>(most) ? there : static_cast<DWORD>(most), &got, nullptr)
                   ? static_cast<int>(got)
                   : -1;
#else
        const auto got = recv(static_cast<int>(m_pipe), to, static_cast<size_t>(most), 0);
        if (got > 0)
            return static_cast<int>(got);
        return got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
#endif
    }

    // Whole, in one write, as Discord takes a frame.
    bool DiscordIpc::write(uint32_t opcode, const std::string &json)
    {
        if (m_pipe == -1)
            return false;
        std::string frame;
        append32(frame, opcode);
        append32(frame, static_cast<uint32_t>(json.size()));
        frame += json;
#ifdef _WIN32
        DWORD sent = 0;
        const bool whole = WriteFile(handle(m_pipe), frame.data(), static_cast<DWORD>(frame.size()), &sent, nullptr) &&
                           sent == frame.size();
#else
#ifdef MSG_NOSIGNAL
        constexpr int kFlags = MSG_NOSIGNAL;
#else
        constexpr int kFlags = 0;
#endif
        const bool whole = send(static_cast<int>(m_pipe), frame.data(), frame.size(), kFlags) == static_cast<ssize_t>(frame.size());
#endif
        if (!whole)
            close();
        return whole;
    }

    bool DiscordIpc::poll()
    {
        char part[4096];
        while (m_pipe != -1)
        {
            const int got = read(part, sizeof part);
            if (got < 0)
                close();
            if (got <= 0)
                break;
            m_in.append(part, static_cast<size_t>(got));
            while (m_in.size() >= 8u)
            {
                const uint32_t opcode = read32(m_in, 0u), length = read32(m_in, 4u);
                if (length > kMostFrame || opcode == kClose)
                {
                    close();
                    return false;
                }
                if (m_in.size() < 8u + length)
                    break;
                const std::string body = m_in.substr(8u, length);
                m_in.erase(0u, 8u + length);
                if (opcode == kPing && !write(kPong, body))
                    return false;
                if (opcode == kFrame && !m_ready)
                    if (const auto said = json::parse(body))
                        m_ready = said->text("evt") == "READY";
            }
        }
        return m_pipe != -1;
    }

    bool DiscordIpc::show(const std::string &activity)
    {
        return write(kFrame, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(processId()) + ",\"activity\":" +
                                 activity + "},\"nonce\":\"" + std::to_string(++m_nonce) + "\"}");
    }

    std::string jsonString(const std::string &latin1)
    {
        std::string out = "\"";
        for (const char at : latin1)
        {
            const auto c = static_cast<unsigned char>(at);
            if (c == '"' || c == '\\')
                (out += '\\') += at;
            else if (c < 0x20u || c >= 0x80u)
            {
                char code[8];
                std::snprintf(code, sizeof code, "\\u%04x", c);
                out += code;
            }
            else
                out += at;
        }
        return out + '"';
    }
}
