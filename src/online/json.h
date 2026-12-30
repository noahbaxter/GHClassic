#pragma once

// JSON, as much as the online service speaks: values by kind, and a parser
// that says only whether the text was one.

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gh2::json
{
    struct Json
    {
        enum Kind
        {
            kNull,
            kBool,
            kNumber,
            kString,
            kArray,
            kObject
        } kind = kNull;
        bool boolean = false;
        double number = 0.0;
        std::string string;
        std::vector<Json> array;
        // Not a pair: libstdc++'s needs a whole Json here.
        struct Member;
        std::vector<Member> object;

        const Json *get(const std::string &name) const;
        std::string text(const std::string &name) const
        {
            const Json *v = get(name);
            return v && v->kind == kString ? v->string : std::string();
        }
        // A number as a T: the nearest one for what is out of its range, and
        // 0 for no number.
        template <typename T = int>
        T as() const
        {
            using Limits = std::numeric_limits<T>;
            if (kind != kNumber || number != number)
                return T{};
            return number <= static_cast<double>(Limits::min())   ? Limits::min()
                   : number >= static_cast<double>(Limits::max()) ? Limits::max()
                                                                  : static_cast<T>(number);
        }
        template <typename T = int>
        T num(const std::string &name) const
        {
            const Json *v = get(name);
            return v ? v->template as<T>() : T{};
        }
        bool flag(const std::string &name) const
        {
            const Json *v = get(name);
            return v && v->kind == kBool && v->boolean;
        }
    };
    struct Json::Member
    {
        std::string key;
        Json value;
    };

    inline const Json *Json::get(const std::string &name) const
    {
        for (const auto &[key, value] : object)
            if (key == name)
                return &value;
        return nullptr;
    }

    struct Parser
    {
        const std::string &text;
        size_t at = 0;
        bool ok = true;

        void space()
        {
            while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\t' || text[at] == '\r'))
                ++at;
        }
        bool take(char c)
        {
            space();
            if (at < text.size() && text[at] == c)
            {
                ++at;
                return true;
            }
            return false;
        }
        static void utf8(std::string &out, uint32_t c)
        {
            if (c < 0x80u)
                out += static_cast<char>(c);
            else if (c < 0x800u)
            {
                out += static_cast<char>(0xc0u | (c >> 6));
                out += static_cast<char>(0x80u | (c & 0x3fu));
            }
            else if (c < 0x10000u)
            {
                out += static_cast<char>(0xe0u | (c >> 12));
                out += static_cast<char>(0x80u | ((c >> 6) & 0x3fu));
                out += static_cast<char>(0x80u | (c & 0x3fu));
            }
            else
            {
                out += static_cast<char>(0xf0u | (c >> 18));
                out += static_cast<char>(0x80u | ((c >> 12) & 0x3fu));
                out += static_cast<char>(0x80u | ((c >> 6) & 0x3fu));
                out += static_cast<char>(0x80u | (c & 0x3fu));
            }
        }
        uint32_t hex4()
        {
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i)
            {
                if (at >= text.size())
                    return ok = false, 0u;
                const char c = text[at++];
                v = v * 16u + static_cast<uint32_t>(c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
            }
            return v;
        }
        std::string str()
        {
            std::string out;
            if (!take('"'))
                return ok = false, out;
            while (at < text.size() && text[at] != '"')
            {
                char c = text[at++];
                if (c != '\\')
                {
                    out += c;
                    continue;
                }
                if (at >= text.size())
                    break;
                c = text[at++];
                switch (c)
                {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u':
                {
                    uint32_t u = hex4();
                    if (u >= 0xd800u && u < 0xdc00u && at + 1u < text.size() && text[at] == '\\' && text[at + 1u] == 'u')
                    {
                        at += 2u;
                        u = 0x10000u + ((u - 0xd800u) << 10) + (hex4() - 0xdc00u);
                    }
                    utf8(out, u);
                    break;
                }
                default: out += c;
                }
            }
            if (at >= text.size())
                return ok = false, out;
            ++at;
            // What the service says ends up a line in state.ini or save.bin,
            // which a newline in it would break out of.
            std::erase_if(out, [](unsigned char c) { return c < 32 || c == 127; });
            return out;
        }
        Json value(int depth = 0)
        {
            Json j;
            space();
            if (at >= text.size() || depth > 32)
                return ok = false, j;
            const char c = text[at];
            if (c == '{')
            {
                ++at;
                j.kind = Json::kObject;
                if (take('}'))
                    return j;
                do
                {
                    std::string key = str();
                    if (!take(':'))
                        return ok = false, j;
                    j.object.push_back({std::move(key), value(depth + 1)});
                } while (ok && take(','));
                if (!take('}'))
                    ok = false;
            }
            else if (c == '[')
            {
                ++at;
                j.kind = Json::kArray;
                if (take(']'))
                    return j;
                do
                    j.array.push_back(value(depth + 1));
                while (ok && take(','));
                if (!take(']'))
                    ok = false;
            }
            else if (c == '"')
            {
                j.kind = Json::kString;
                j.string = str();
            }
            else if (text.compare(at, 4u, "true") == 0 || text.compare(at, 5u, "false") == 0)
            {
                j.kind = Json::kBool;
                j.boolean = text[at] == 't';
                at += j.boolean ? 4u : 5u;
            }
            else if (text.compare(at, 4u, "null") == 0)
                at += 4u;
            else
            {
                char *end = nullptr;
                j.number = std::strtod(text.c_str() + at, &end);
                if (end == text.c_str() + at)
                    return ok = false, j;
                j.kind = Json::kNumber;
                at = static_cast<size_t>(end - text.c_str());
            }
            return j;
        }
    };

    inline std::optional<Json> parse(const std::string &text)
    {
        Parser p{text};
        Json j = p.value();
        return p.ok ? std::optional<Json>(std::move(j)) : std::nullopt;
    }
}
