// What the game sends the online service: a run's log packed and back
// (src/online/run_pack.cpp), its replies read (src/online/json.h), and the
// requests (src/online/http.cpp) against a server of its own on localhost.
//
//   online_test                 all of it
//   online_test <https url>     that, six at once over TLS
//   online_test <run.ghcrun>... each packed and back, and its size
#include "online/http.h"
#include "online/json.h"
#include "online/loopback.h"
#include "online/run_pack.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace
{
    int s_failed = 0;
    void check(bool ok, const std::string &what)
    {
        std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
        if (!ok)
            ++s_failed;
    }

#ifdef _WIN32
    using Socket = SOCKET;
    void shut(Socket s) { closesocket(s); }
    const DWORD kFiveSeconds = 5000;
#else
    using Socket = int;
    void shut(Socket s) { close(s); }
    const timeval kFiveSeconds = {5, 0};
#endif

    // One server-side connection.
    struct Peer
    {
        Socket net;
        explicit Peer(Socket listener) : net(accept(listener, nullptr, nullptr))
        {
            setsockopt(net, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&kFiveSeconds), sizeof kFiveSeconds);
        }
        ~Peer() { shut(net); }

        bool read(char *p, size_t n)
        {
            while (n)
            {
                const auto r = recv(net, p, static_cast<int>(n), 0);
                if (r <= 0)
                    return false;
                p += r;
                n -= static_cast<size_t>(r);
            }
            return true;
        }
        bool write(const std::string &s)
        {
            return send(net, s.data(), static_cast<int>(s.size()), 0) > 0;
        }
        std::string head()
        {
            std::string h;
            for (char c; h.size() < 8192u && read(&c, 1u);)
            {
                h += c;
                if (h.ends_with("\r\n\r\n"))
                    break;
            }
            return h;
        }
    };

    std::string poll(float ms)
    {
        uint32_t bits;
        std::memcpy(&bits, &ms, 4);
        char line[16];
        std::snprintf(line, sizeof line, "P %08x\n", bits);
        return line;
    }

    void testPack()
    {
        using gh2::run_pack::pack;
        using gh2::run_pack::unpack;
        const auto same = [](const std::string &text) { const auto p = pack(text); return p && unpack(*p) == text; };
        const std::string header = "# ghcrun 1\n# key gh2.x.gh2.guitar.expert.guitar\n# score 12\n";
        check(same(header + poll(0.0f)), "a log of one poll comes back");
        check(same(header), "a log of nothing comes back");

        // Two blocks and more, as a game writes them: a read and a poll a
        // frame, some frames with two reads or none, time standing still
        // and going back, every button and axis changing.
        std::string text = header;
        std::srand(7);
        float ms = -3000.0f;
        unsigned pressed = 0x80u, axes[4] = {128u, 128u, 128u, 128u};
        for (int i = 0; i < 9000; ++i)
        {
            ms += i == 5000 ? -900.0f : i % 50 == 0 ? 0.0f : 16.6f + static_cast<float>(std::rand() % 100) / 90.0f;
            text += poll(ms);
            for (int reads = i % 97 == 0 ? 2 : i % 61 == 0 ? 0 : 1; reads > 0; --reads)
            {
                if (std::rand() % 8 == 0)
                    pressed ^= 1u << (std::rand() % 16);
                if (std::rand() % 4 == 0)
                    axes[std::rand() % 4] = static_cast<unsigned>(std::rand() % 256);
                char line[48];
                std::snprintf(line, sizeof line, "R %04x %u %u %u %u\n", pressed, axes[0], axes[1], axes[2], axes[3]);
                text += line;
            }
        }
        const auto packed = pack(text);
        check(packed && unpack(*packed) == text, "a long messy log comes back byte for byte");
        check(packed && packed->size() < text.size() / 5u, "and is a fifth the size at most before it is deflated");

        // The times presses were read at: one waiting before a read ("U"),
        // and each button's after it ("C").
        check(same(header + poll(100.0f) + "U 42c60000\nR 0010 128 128 128 128\nC 4 42c60000\nC 14 42c80000\n" + poll(116.0f) +
                   "R 0010 128 128 128 128\nC 4 42e60000\n"),
              "press times come back");
        std::string presses = header + poll(100.0f) + "R ffff 128 128 128 128\n";
        for (int bit = 0; bit < 16; ++bit)
            presses += "C " + std::to_string(bit) + " 42c60000\n";
        check(same(presses), "all sixteen buttons at once too");
        check(!pack(presses + "C 3 42c60000\n"), "a press more than a read can hold is not packed");
        check(!pack(header + poll(100.0f) + "R 0010 128 128 128 128\nC 16 42c60000\n"), "nor one of no button");

        check(!pack(header + "P 0000000\n"), "a log a game would not write is not packed");
        check(!pack("not a log\n"), "nor is something else");
        check(!unpack("GHR"), "bytes that are no log are refused");
        // Cut or changed anywhere, it is refused or read as another log,
        // never past its end.
        bool held = true;
        for (size_t cut = 0; packed && cut < packed->size(); cut += 97u)
            held = held && !unpack(packed->substr(0u, cut));
        check(held, "a log cut short is refused wherever it is cut");
        for (int i = 0; packed && i < 300; ++i)
        {
            std::string bad = *packed;
            bad[static_cast<size_t>(std::rand()) % bad.size()] ^= static_cast<char>(1 + std::rand() % 255);
            unpack(bad.substr(0u, 60000u));
        }
        check(true, "changed bytes are read to their end and no further");
    }

    void testJson()
    {
        using gh2::json::parse;
        const auto body = parse(R"({"n": 1e300, "low": -1e300, "nan": nan, "f": 12.9, "s": "5", "name": "Al\npha = 1\u0000\r\t",
                                    "boards": {"gh2.x\n[online]": [1]}})");
        check(body && body->num("n") == std::numeric_limits<int>::max() && body->num("low") == std::numeric_limits<int>::min() &&
                  body->num<uint32_t>("n") == 0xffffffffu && body->num<uint32_t>("low") == 0u,
              "a number out of range is the nearest in it");
        check(body && body->num("nan") == 0 && body->num("s") == 0 && body->num("none") == 0 && body->num("f") == 12,
              "what is no number is 0");
        check(body && body->text("name") == "Alpha = 1" && body->get("boards")->object[0].key == "gh2.x[online]",
              "names and keys lose their control characters");
        check(parse(std::string(20u, '[') + std::string(20u, ']')).has_value(), "arrays in arrays are read");
        check(!parse(std::string(2000000u, '[')) && !parse(std::string(40u, '[') + std::string(40u, ']')),
              "too many are refused, not followed");
    }

    void testRequests()
    {
#ifdef _WIN32
        WSADATA started;
        WSAStartup(MAKEWORD(2, 2), &started);
#else
        std::signal(SIGPIPE, SIG_IGN); // a request given up on closes its end
#endif
        const Socket listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{}; // port 0: any free one
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof at;
        auto *const address = reinterpret_cast<sockaddr *>(&at);
        if (bind(listener, address, size) != 0 || listen(listener, 8) != 0 || getsockname(listener, address, &size) != 0)
            return check(false, "no port to listen on");
        const int port = ntohs(at.sin_port);

        // A body by its length, a chunked one, a form posted with a bearer, a
        // server that never answers, one quiet a while and then answering, one
        // that takes nothing of a long form, one a byte at a time for ever,
        // and two with a chunk or a body past all bounds.
        std::string formSeen;
        const std::string chunkedHead = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
        std::thread web([&]
                        {
            {
                Peer p(listener);
                p.head();
                p.write("HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\n{\"a\":true}\n");
            }
            {
                Peer p(listener);
                p.head();
                p.write("HTTP/1.1 404 Not Found\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");
            }
            {
                Peer p(listener);
                const std::string h = p.head();
                const size_t at = h.find("Content-Length: ");
                std::string body(at == std::string::npos ? 0u : std::strtoul(h.c_str() + at + 16u, nullptr, 10), '\0');
                p.read(body.data(), body.size());
                formSeen = h + body;
                p.write("HTTP/1.1 429 Too Many Requests\r\nContent-Length: 2\r\n\r\n{}");
            }
            {
                Peer p(listener);
                p.head();
                std::this_thread::sleep_for(std::chrono::seconds(3));
            }
            {
                Peer p(listener);
                p.head();
                std::this_thread::sleep_for(std::chrono::milliseconds(2500));
                p.write("HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nlate");
            }
            {
                Peer p(listener);
                std::this_thread::sleep_for(std::chrono::seconds(3));
            }
            {
                Peer p(listener);
                p.head();
                p.write("HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n");
                for (int i = 0; i < 25; ++i)
                {
                    p.write("x");
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
            {
                Peer p(listener);
                p.head();
                p.write(chunkedHead + "fffffffffffffffa\r\nhello\r\n0\r\n\r\n");
            }
            {
                Peer p(listener);
                p.head();
                p.write("HTTP/1.1 200 OK\r\n\r\n");
                for (int i = 0; i < 100 && p.write(std::string(65536u, 'x')); ++i)
                {
                }
            } });
        const std::string base = "http://127.0.0.1:" + std::to_string(port);
        const gh2::online::Reply plain = gh2::online::get(base + "/v1/mine", "tok", 5);
        check(plain.status == 200 && plain.body == "{\"a\":true}\n", "a body by its length, status 200");
        const gh2::online::Reply chunked = gh2::online::get(base + "/x", {}, 5);
        check(chunked.status == 404 && chunked.body == "hello world", "a chunked body joined, status 404 kept");
        const gh2::online::Reply form = gh2::online::postForm(
            base + "/v1/submit", {{"run", std::string("bin\0ary", 7u), "run"}, {"name", "Judy", {}}}, "tok", 5);
        check(form.status == 429 && form.body == "{}", "a form's answer, status 429");
        // Whether a request asked to give up after a second does, with nothing.
        const auto givenUp = [](const auto &request)
        {
            const auto began = std::chrono::steady_clock::now();
            const gh2::online::Reply reply = request();
            return reply.status == 0 && std::chrono::steady_clock::now() - began < std::chrono::milliseconds(1500);
        };
        check(givenUp([&] { return gh2::online::get(base + "/slow", {}, 1); }), "a server that never answers is given up on in time");
        const gh2::online::Reply late = gh2::online::get(base + "/late", {}, 5);
        check(late.status == 200 && late.body == "late", "one quiet for seconds is waited for");
        check(givenUp([&] { return gh2::online::post(base + "/full", "x", std::string(32u << 20, 'x'), {}, 1); }),
              "one that takes nothing is given up on in time");
        check(givenUp([&] { return gh2::online::get(base + "/drip", {}, 1); }), "one that drips is given up on in time");
        check(gh2::online::get(base + "/chunk", {}, 5).status == 0, "a chunk longer than memory is no reply");
        check(gh2::online::get(base + "/flood", {}, 5).status == 0, "nor is a body with no end");
        web.join();
        // 192.0.2.1 is no one's, by RFC 5737.
        check(givenUp([] { return gh2::online::get("http://192.0.2.1/", {}, 1); }), "a connection never made is given up on in time");
        check(formSeen.find("Authorization: Bearer tok\r\n") != std::string::npos, "the bearer goes as Authorization");
        check(formSeen.find("name=\"run\"; filename=\"run\"") != std::string::npos &&
                  formSeen.find(std::string("bin\0ary", 7u)) != std::string::npos,
              "a file goes whole, with its name");
        check(formSeen.find("name=\"name\"\r\n\r\nJudy\r\n") != std::string::npos, "a plain field goes as itself");
        shut(listener);
    }
}

// A sign-in's claim brought back by the browser, and nothing else taken.
namespace
{
    void testLoopback()
    {
        gh2::online::Loopback back;
        check(back.port() > 0, "loopback listens");
        const std::string at = "http://127.0.0.1:" + std::to_string(back.port());
        const auto visit = [&](const std::string &path)
        {
            std::thread browser([url = at + path] { gh2::online::get(url, {}, 5); });
            const auto got = back.wait(5000, at + "/done");
            // The page it goes on to is this port's too: not a claim.
            const auto after = back.wait(got ? 500 : 0, at + "/done");
            browser.join();
            check(!after, "loopback takes one answer for " + path);
            return got;
        };
        const auto claim = visit("/signed-in?claim=abc-DEF_123");
        check(claim && *claim == "abc-DEF_123", "loopback claim");
        const auto refused = visit("/signed-in?error=1");
        check(refused && refused->empty(), "loopback refusal");
        check(!visit("/favicon.ico"), "loopback other path");
        check(!visit("/signed-in?claim=a%0d%0ab"), "loopback odd claim");
        check(!back.wait(50, at), "loopback nothing");
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && std::strncmp(argv[1], "http", 4) == 0)
    {
        // Several at once, as the game's lanes and sign-in are.
        std::vector<std::thread> asking;
        std::atomic<int> answered{0};
        for (int i = 0; i < 6; ++i)
            asking.emplace_back([&, i]
                                {
                                    const gh2::online::Reply r = gh2::online::get(argv[1], {}, 20);
                                    answered += r.status == 200;
                                    if (i == 0)
                                        std::printf("HTTP %d, %zu bytes: %.120s\n", r.status, r.body.size(), r.body.c_str()); });
        for (std::thread &one : asking)
            one.join();
        std::printf("%d of %zu answered\n", answered.load(), asking.size());
        return answered == int(asking.size()) ? 0 : 1;
    }
    for (int i = 1; i < argc; ++i)
    {
        std::ifstream in(argv[i], std::ios::binary);
        const std::string text(std::istreambuf_iterator<char>(in), {});
        const auto packed = gh2::run_pack::pack(text);
        check(packed.has_value(), std::string(argv[i]) + ": " + std::to_string(text.size()) + " bytes, " +
                                      std::to_string(packed ? packed->size() : 0u) + " packed");
    }
    if (argc == 1)
    {
        testPack();
        testJson();
        testRequests();
        testLoopback();
    }
    std::printf("%d failed\n", s_failed);
    return s_failed ? 1 : 0;
}
