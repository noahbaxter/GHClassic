#pragma once

// The online service's requests, by libcurl, one connection each, blocking:
// run them off the game's thread.

#include <string>
#include <vector>

namespace gh2::online
{
    // What the service said: its HTTP status (0 if no reply came in time) and
    // body, the body whatever the status.
    struct Reply
    {
        int status = 0;
        std::string body;
    };

    // A multipart form's field: a file's when `filename` is set.
    struct Field
    {
        std::string name, value, filename;
    };

    // Each gives up after `seconds`, from the connecting to the reply's last
    // byte. A bearer, if given, goes as the Authorization header.
    Reply get(const std::string &url, const std::string &bearer, int seconds);
    Reply post(const std::string &url, const std::string &type, const std::string &body, const std::string &bearer,
               int seconds);
    Reply postForm(const std::string &url, const std::vector<Field> &fields, const std::string &bearer, int seconds);

    // Text percent-encoded, to go in a query.
    std::string escaped(const std::string &text);
    // 24 random url-safe characters no one can guess.
    std::string randomId();
}
