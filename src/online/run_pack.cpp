#include "online/run_pack.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gh2::run_pack
{
    namespace
    {
        constexpr char kMagic[4] = {'G', 'H', 'R', '2'};
        constexpr uint32_t kBlock = 4096u;
        constexpr uint64_t kNever = UINT64_MAX;

        void put(std::string &out, uint64_t n)
        {
            for (; n > 127u; n >>= 7u)
                out += static_cast<char>(n | 128u);
            out += static_cast<char>(n);
        }

        // A poll's time as if it came the usual time after the last.
        uint32_t expected(bool polled, uint32_t last, float period)
        {
            return polled ? std::bit_cast<uint32_t>(std::bit_cast<float>(last) + period) : 0u;
        }

        uint64_t zigzag(int64_t n) { return n < 0 ? uint64_t(-n) * 2u - 1u : uint64_t(n) * 2u; }
        int64_t unzigzag(uint64_t n) { return n & 1u ? -int64_t(n >> 1u) - 1 : int64_t(n >> 1u); }

        void line(std::string &out, const Entry &e)
        {
            char text[48];
            if (e.poll)
            {
                std::snprintf(text, sizeof text, "P %08x\n", e.ms);
                out += text;
                return;
            }
            if (e.hasUnread)
            {
                std::snprintf(text, sizeof text, "U %08x\n", e.unread);
                out += text;
            }
            std::snprintf(text, sizeof text, "R %04x %u %u %u %u\n", e.pressed, e.axes[0], e.axes[1], e.axes[2], e.axes[3]);
            out += text;
            for (uint8_t i = 0; i < e.presses; ++i)
            {
                std::snprintf(text, sizeof text, "C %u %08x\n", e.press[i].bit, e.press[i].ms);
                out += text;
            }
        }

        // The log's lines past its header, which ends at `from`; none where
        // one is not a log's.
        std::optional<std::vector<Entry>> read(const std::string &text, size_t from)
        {
            std::vector<Entry> entries;
            bool unreadHeld = false;
            uint32_t unreadBits = 0u;
            while (from < text.size())
            {
                const size_t end = text.find('\n', from);
                if (end == std::string::npos)
                    return std::nullopt;
                const std::string one = text.substr(from, end - from);
                from = end + 1u;
                Entry e;
                unsigned p, a[4];
                uint32_t bits;
                if (std::sscanf(one.c_str(), "P %x", &e.ms) == 1)
                {
                    if (unreadHeld)
                        return std::nullopt;
                    e.poll = true;
                }
                else if (std::sscanf(one.c_str(), "U %x", &bits) == 1)
                {
                    if (unreadHeld)
                        return std::nullopt;
                    unreadHeld = true;
                    unreadBits = bits;
                    continue;
                }
                else if (std::sscanf(one.c_str(), "C %u %x", &p, &bits) == 2)
                {
                    // After its read, in order, at most one a bit.
                    if (entries.empty() || entries.back().poll || entries.back().presses >= 16u || p >= 16u)
                        return std::nullopt;
                    Entry &last = entries.back();
                    last.press[last.presses++] = {static_cast<uint8_t>(p), bits};
                    continue;
                }
                else if (std::sscanf(one.c_str(), "R %x %u %u %u %u", &p, &a[0], &a[1], &a[2], &a[3]) == 5)
                {
                    e.pressed = static_cast<uint16_t>(p);
                    for (size_t i = 0; i < 4u; ++i)
                        e.axes[i] = static_cast<uint8_t>(a[i]);
                    e.hasUnread = unreadHeld;
                    e.unread = unreadBits;
                    unreadHeld = false;
                }
                else
                    return std::nullopt;
                entries.push_back(e);
            }
            return unreadHeld ? std::nullopt : std::optional(std::move(entries));
        }

        // The usual time between polls: the middle one.
        float usualGap(const std::vector<Entry> &entries)
        {
            std::vector<float> gaps;
            float last = -1.0f;
            for (const Entry &e : entries)
            {
                if (!e.poll)
                    continue;
                const float ms = std::bit_cast<float>(e.ms);
                if (last >= 0.0f)
                    gaps.push_back(ms - last);
                last = ms;
            }
            if (gaps.empty())
                return 16.667f;
            const auto middle = gaps.begin() + static_cast<std::ptrdiff_t>(gaps.size() / 2u);
            std::nth_element(gaps.begin(), middle, gaps.end());
            return *middle;
        }
    }

    std::optional<std::string> pack(const std::string &text)
    {
        size_t header = 0u;
        while (header < text.size() && text[header] == '#')
        {
            const size_t end = text.find('\n', header);
            if (end == std::string::npos)
                return std::nullopt;
            header = end + 1u;
        }
        const auto parsed = read(text, header);
        if (!parsed)
            return std::nullopt;
        const std::vector<Entry> &entries = *parsed;
        const float period = usualGap(entries);

        std::string out(kMagic, sizeof kMagic);
        put(out, header);
        out.append(text, 0u, header);
        out.append(reinterpret_cast<const char *>(&period), 4u);
        put(out, entries.size());
        bool lastPoll = false, polled = false;
        uint32_t ms = 0u;
        Entry pad{false, 0u, 0u, {128u, 128u, 128u, 128u}};
        for (size_t from = 0u; from < entries.size(); from += kBlock)
        {
            std::array<std::string, 5> columns;
            uint64_t turns = 0u, toButtons = 0u, toAxes = 0u, toPresses = 0u;
            for (size_t i = from; i < std::min<size_t>(from + kBlock, entries.size()); ++i)
            {
                const Entry &e = entries[i];
                if (e.poll == lastPoll)
                {
                    put(columns[0], turns);
                    turns = 0u;
                }
                else
                    ++turns;
                lastPoll = e.poll;
                if (e.poll)
                {
                    put(columns[1], zigzag(int64_t(e.ms) - int64_t(expected(polled, ms, period))));
                    ms = e.ms;
                    polled = true;
                    continue;
                }
                ++toButtons;
                ++toAxes;
                ++toPresses;
                if (e.hasUnread || e.presses != 0u)
                {
                    put(columns[4], toPresses);
                    put(columns[4], uint64_t(e.hasUnread) | uint64_t(e.presses) << 1u);
                    if (e.hasUnread)
                        put(columns[4], zigzag(int64_t(e.unread) - int64_t(ms)));
                    for (uint8_t i = 0; i < e.presses; ++i)
                    {
                        put(columns[4], e.press[i].bit);
                        put(columns[4], zigzag(int64_t(e.press[i].ms) - int64_t(ms)));
                    }
                    toPresses = 0u;
                }
                if (e.pressed != pad.pressed)
                {
                    put(columns[2], toButtons);
                    put(columns[2], uint64_t(e.pressed ^ pad.pressed));
                    toButtons = 0u;
                }
                if (e.axes != pad.axes)
                {
                    uint64_t changed = 0u;
                    for (size_t a = 0; a < 4u; ++a)
                        if (e.axes[a] != pad.axes[a])
                            changed |= 1u << a;
                    put(columns[3], toAxes << 4u | changed);
                    for (size_t a = 0; a < 4u; ++a)
                        if (changed >> a & 1u)
                            columns[3] += static_cast<char>(e.axes[a] - pad.axes[a]);
                    toAxes = 0u;
                }
                pad = e;
            }
            for (const std::string &column : columns)
                put(out, column.size());
            for (const std::string &column : columns)
                out += column;
        }
        const auto back = unpack(out);
        return back && *back == text ? std::optional(std::move(out)) : std::nullopt;
    }

    std::optional<std::string> unpack(const std::string &packed)
    {
        Reader in(reinterpret_cast<const uint8_t *>(packed.data()), packed.size());
        std::string out = in.header();
        for (Entry e; in.next(e);)
            line(out, e);
        return in.bad() ? std::nullopt : std::optional(std::move(out));
    }

    Reader::Reader(const uint8_t *bytes, size_t size) : m_in{bytes, bytes + size}
    {
        if (size < sizeof kMagic || std::memcmp(bytes, kMagic, sizeof kMagic) != 0)
        {
            m_bad = true;
            return;
        }
        m_in.at += sizeof kMagic;
        const uint64_t header = number(m_in);
        if (m_bad || header > size_t(m_in.end - m_in.at) || size_t(m_in.end - m_in.at) - header < 4u)
        {
            m_bad = true;
            return;
        }
        m_header.assign(reinterpret_cast<const char *>(m_in.at), header);
        m_in.at += header;
        std::memcpy(&m_period, m_in.at, 4);
        m_in.at += 4;
        m_count = number(m_in);
    }

    uint64_t Reader::number(Bytes &from)
    {
        uint64_t n = 0u;
        for (unsigned shift = 0u; from.at < from.end && shift < 64u; shift += 7u)
        {
            const uint8_t byte = *from.at++;
            n |= uint64_t(byte & 127u) << shift;
            if (byte < 128u)
                return n;
        }
        m_bad = true;
        return 0u;
    }

    bool Reader::block()
    {
        std::array<uint64_t, kColumns> sizes{};
        for (size_t c = 0; c < kColumns; ++c)
            sizes[c] = number(m_in);
        for (size_t c = 0; c < kColumns && !m_bad; ++c)
        {
            if (sizes[c] > size_t(m_in.end - m_in.at))
                m_bad = true;
            else
            {
                m_columns[c] = {m_in.at, m_in.at + sizes[c]};
                m_in.at += sizes[c];
            }
        }
        if (m_bad)
            return false;
        m_blockLeft = kBlock;
        m_turns = next(0u);
        m_toButtons = next(2u);
        nextAxes();
        m_toPresses = next(4u);
        return true;
    }

    uint64_t Reader::next(size_t column)
    {
        Bytes &from = m_columns[column];
        return from.at < from.end ? number(from) : kNever;
    }

    void Reader::nextAxes()
    {
        const uint64_t axes = next(3u);
        m_toAxes = axes == kNever ? kNever : axes >> 4u;
        m_axesChanged = axes & 15u;
    }

    bool Reader::next(Entry &out)
    {
        if (m_bad || m_read == m_count || (m_blockLeft == 0u && !block()))
            return false;
        ++m_read;
        --m_blockLeft;
        bool poll = !m_lastPoll;
        if (m_turns == 0u)
        {
            poll = m_lastPoll;
            m_turns = next(0u);
        }
        else if (m_turns != kNever)
            --m_turns;
        m_lastPoll = poll;
        if (poll)
        {
            const uint64_t n = number(m_columns[1]);
            m_ms = static_cast<uint32_t>(int64_t(expected(m_polled, m_ms, m_period)) + unzigzag(n));
            m_polled = true;
            out = {true, m_ms, 0u, {}};
            return !m_bad;
        }
        if (m_toButtons != kNever && --m_toButtons == 0u)
        {
            m_pad.pressed ^= static_cast<uint16_t>(number(m_columns[2]));
            m_toButtons = next(2u);
        }
        if (m_toAxes != kNever && --m_toAxes == 0u)
        {
            for (size_t a = 0; a < 4u; ++a)
                if (m_axesChanged >> a & 1u)
                {
                    if (m_columns[3].at == m_columns[3].end)
                        m_bad = true;
                    else
                        m_pad.axes[a] = static_cast<uint8_t>(m_pad.axes[a] + *m_columns[3].at++);
                }
            nextAxes();
        }
        out = m_pad;
        if (m_toPresses != kNever && --m_toPresses == 0u)
        {
            const uint64_t flags = number(m_columns[4]);
            const auto relative = [this]() { return static_cast<uint32_t>(int64_t(m_ms) + unzigzag(number(m_columns[4]))); };
            out.hasUnread = flags & 1u;
            if (out.hasUnread)
                out.unread = relative();
            if ((flags >> 1u) > out.press.size())
                m_bad = true;
            else
                for (uint64_t i = 0; i < flags >> 1u; ++i)
                {
                    out.press[i].bit = static_cast<uint8_t>(number(m_columns[4]));
                    out.press[i].ms = relative();
                    ++out.presses;
                }
            m_toPresses = next(4u);
        }
        return !m_bad;
    }
}
