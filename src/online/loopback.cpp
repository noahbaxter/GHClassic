#include "online/loopback.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>

namespace gh2::online
{
    namespace
    {
#ifdef _WIN32
        using Socket = SOCKET;
        void shut(Socket s) { closesocket(s); }
        constexpr int kSend = 0;
#else
        using Socket = int;
        void shut(Socket s) { close(s); }
#ifdef MSG_NOSIGNAL
        constexpr int kSend = MSG_NOSIGNAL;
#else
        constexpr int kSend = 0;
#endif
#endif
        constexpr intptr_t kNone = -1;
        // A browser opens connections it may send nothing on.
        constexpr int kReadMs = 1000;
        constexpr size_t kMostRequest = 8192u, kMostClaim = 128u;

        bool readable(Socket s, int ms)
        {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s, &set);
            timeval wait{};
            wait.tv_sec = ms / 1000;
            wait.tv_usec = (ms % 1000) * 1000;
            return select(static_cast<int>(s) + 1, &set, nullptr, nullptr, &wait) > 0;
        }

        // The request's head, cut short if it stops coming.
        std::string head(Socket s)
        {
            std::string text;
            char part[1024];
            while (text.size() < kMostRequest && text.find("\r\n\r\n") == std::string::npos && readable(s, kReadMs))
            {
                const auto got = recv(s, part, sizeof part, 0);
                if (got <= 0)
                    break;
                text.append(part, static_cast<size_t>(got));
            }
            return text;
        }

        void answer(Socket s, const std::string &status, const std::string &location)
        {
            const std::string text = "HTTP/1.1 " + status + "\r\n" + (location.empty() ? "" : "Location: " + location + "\r\n") +
                                     "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(s, text.data(), static_cast<int>(text.size()), kSend);
        }
    }

    Loopback::Loopback()
    {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
        const Socket s = socket(AF_INET, SOCK_STREAM, 0);
        m_socket = static_cast<intptr_t>(s);
        if (m_socket == kNone)
            return;
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof at;
        if (bind(s, reinterpret_cast<sockaddr *>(&at), size) == 0 && listen(s, 8) == 0 &&
            getsockname(s, reinterpret_cast<sockaddr *>(&at), &size) == 0)
            m_port = ntohs(at.sin_port);
    }

    Loopback::~Loopback()
    {
        if (m_socket != kNone)
            shut(static_cast<Socket>(m_socket));
#ifdef _WIN32
        WSACleanup();
#endif
    }

    std::optional<std::string> Loopback::wait(int ms, const std::string &page)
    {
        const Socket s = static_cast<Socket>(m_socket);
        if (m_port == 0 || !readable(s, ms))
            return std::nullopt;
        const Socket browser = accept(s, nullptr, nullptr);
        if (static_cast<intptr_t>(browser) == kNone)
            return std::nullopt;
#ifdef SO_NOSIGPIPE
        const int on = 1;
        setsockopt(browser, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
        const std::string request = head(browser);
        const std::string line = request.substr(0, request.find("\r\n"));
        constexpr const char *kClaim = "GET /signed-in?claim=", *kError = "GET /signed-in?error=1 ";
        std::optional<std::string> got;
        if (line.starts_with(kError))
            got = "";
        else if (line.starts_with(kClaim))
        {
            const std::string rest = line.substr(std::string(kClaim).size());
            const std::string claim = rest.substr(0, rest.find(' '));
            if (!claim.empty() && claim.size() <= kMostClaim &&
                std::all_of(claim.begin(), claim.end(), [](unsigned char c)
                            { return std::isalnum(c) || c == '-' || c == '_'; }))
                got = claim;
        }
        if (got)
            answer(browser, "302 Found", got->empty() ? page + "?error=1" : page);
        else
            answer(browser, "404 Not Found", "");
        shut(browser);
        return got;
    }
}
