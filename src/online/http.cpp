#include "online/http.h"

#include <curl/curl.h>
#ifdef __linux__
#include <dlfcn.h>
#endif

#include <cctype>
#include <iostream>
#include <memory>
#include <random>

namespace gh2::online
{
    namespace
    {
        constexpr size_t kMostReply = 4u << 20; // the most a reply can be, many times the service's longest

        struct Curl
        {
            decltype(&curl_global_init) globalInit = nullptr;
            decltype(&curl_easy_init) init = nullptr;
            decltype(&curl_easy_setopt) set = nullptr;
            decltype(&curl_easy_perform) perform = nullptr;
            decltype(&curl_easy_getinfo) info = nullptr;
            decltype(&curl_easy_strerror) error = nullptr;
            decltype(&curl_easy_cleanup) cleanup = nullptr;
            decltype(&curl_slist_append) append = nullptr;
            decltype(&curl_slist_free_all) freeList = nullptr;
            bool ok = false;

            Curl()
            {
#ifdef __linux__
                // The system's, opened here so the game still starts without
                // one: Debian's name for its GnuTLS build second.
                void *lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
                if (!lib)
                    lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW | RTLD_LOCAL);
                if (!lib)
                {
                    std::cerr << "[http] no libcurl on this system: online is off" << std::endl;
                    return;
                }
                const auto find = [lib](auto &function, const char *name)
                { function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(lib, name)); return function != nullptr; };
                ok = find(globalInit, "curl_global_init") && find(init, "curl_easy_init") && find(set, "curl_easy_setopt") &&
                     find(perform, "curl_easy_perform") && find(info, "curl_easy_getinfo") && find(error, "curl_easy_strerror") &&
                     find(cleanup, "curl_easy_cleanup") && find(append, "curl_slist_append") && find(freeList, "curl_slist_free_all");
#else
                globalInit = &curl_global_init;
                init = &curl_easy_init;
                set = &curl_easy_setopt;
                perform = &curl_easy_perform;
                info = &curl_easy_getinfo;
                error = &curl_easy_strerror;
                cleanup = &curl_easy_cleanup;
                append = &curl_slist_append;
                freeList = &curl_slist_free_all;
                ok = true;
#endif
                ok = ok && globalInit(CURL_GLOBAL_DEFAULT) == CURLE_OK;
            }
        };

        // Made ready once, by whichever thread asks first.
        const Curl &curl()
        {
            static const Curl one;
            return one;
        }

        size_t take(char *data, size_t, size_t size, void *into)
        {
            std::string &body = *static_cast<std::string *>(into);
            if (body.size() + size > kMostReply)
                return 0u; // which ends the request
            body.append(data, size);
            return size;
        }

        // A GET, or a POST of `body` when it is given.
        Reply request(const std::string &url, const std::string &type, const std::string *body, const std::string &bearer,
                      int seconds)
        {
            const Curl &c = curl();
            const std::unique_ptr<CURL, decltype(c.cleanup)> handle(c.ok ? c.init() : nullptr, c.cleanup);
            if (!handle)
                return {};
            CURL *const h = handle.get();
            // No wait for a server's go-ahead before a long body.
            std::unique_ptr<curl_slist, decltype(c.freeList)> headers(c.append(nullptr, "Expect:"), c.freeList);
            if (!bearer.empty())
                c.append(headers.get(), ("Authorization: Bearer " + bearer).c_str());
            if (body)
            {
                c.append(headers.get(), ("Content-Type: " + type).c_str());
                c.set(h, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body->size()));
                c.set(h, CURLOPT_POSTFIELDS, body->data());
            }
            Reply reply;
            c.set(h, CURLOPT_URL, url.c_str());
            c.set(h, CURLOPT_USERAGENT, "GHClassic");
            c.set(h, CURLOPT_HTTPHEADER, headers.get());
            c.set(h, CURLOPT_TIMEOUT, static_cast<long>(seconds));
            c.set(h, CURLOPT_NOSIGNAL, 1L); // other threads' signals are left alone
            c.set(h, CURLOPT_WRITEFUNCTION, &take);
            c.set(h, CURLOPT_WRITEDATA, &reply.body);
#ifdef _WIN32
            // Windows asks whether a certificate was revoked: a server for
            // that being down is no reason to refuse ours.
            c.set(h, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT));
#endif
            if (const CURLcode failed = c.perform(h); failed != CURLE_OK)
            {
                std::cerr << "[http] no reply: " << c.error(failed) << std::endl;
                return {};
            }
            long status = 0;
            c.info(h, CURLINFO_RESPONSE_CODE, &status);
            reply.status = static_cast<int>(status);
            return reply;
        }
    }

    Reply get(const std::string &url, const std::string &bearer, int seconds)
    {
        return request(url, {}, nullptr, bearer, seconds);
    }

    Reply post(const std::string &url, const std::string &type, const std::string &body, const std::string &bearer,
               int seconds)
    {
        return request(url, type, &body, bearer, seconds);
    }

    Reply postForm(const std::string &url, const std::vector<Field> &fields, const std::string &bearer, int seconds)
    {
        const std::string boundary = "ghc" + randomId();
        std::string body;
        for (const Field &f : fields)
        {
            body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + f.name + "\"";
            if (!f.filename.empty())
                body += "; filename=\"" + f.filename + "\"\r\nContent-Type: application/octet-stream";
            body += "\r\n\r\n" + f.value + "\r\n";
        }
        body += "--" + boundary + "--\r\n";
        return request(url, "multipart/form-data; boundary=" + boundary, &body, bearer, seconds);
    }

    std::string escaped(const std::string &text)
    {
        static const char *hex = "0123456789ABCDEF";
        std::string out;
        for (const unsigned char c : text)
        {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
                out += static_cast<char>(c);
            else
                out += {'%', hex[c >> 4], hex[c & 15]};
        }
        return out;
    }

    std::string randomId()
    {
        // The system's own random numbers on all three platforms.
        std::random_device random;
        std::string out;
        while (out.size() < 24u)
            out += "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"[random() & 63u];
        return out;
    }
}
