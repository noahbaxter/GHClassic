#pragma once

// A run's log (dev/run_log.h) packed small to be sent, kept and judged,
// nothing lost: about 70 bytes a second once deflated, the text's 2 KB. The
// game packs, and ghc-server's judge, which compiles this file, reads it back
// entry by entry as it replays.
//
//   "GHR2", the format's version: a reader takes only its own
//   the log's header lines as they are: their size, then them
//   the usual time between polls, as a float
//   the number of entries, then blocks of up to kBlock of them, each its
//   five columns' sizes and then the columns:
//     kinds    how many times polls and pad reads took turns before one didn't
//     times    each poll's time, its float's bits less those of the one
//              before plus the usual
//     buttons  how many reads till they changed, and to what (exclusive or)
//     axes     the same, and which of the four, each by how much
//     presses  how many reads till one with press times, then its flags (the
//              press unread before it, how many bits it saw change), and
//              each one's float bits less the last poll's
//
// Numbers are LEB128, the signed ones zigzagged.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace gh2::run_pack
{
    // A pad read's press time: the song ms a bit changed at, as float bits.
    struct Press
    {
        uint8_t bit = 0u;
        uint32_t ms = 0u;
    };

    struct Entry
    {
        bool poll = false;
        uint32_t ms = 0u; // a poll's song ms, as float bits
        uint16_t pressed = 0u;
        std::array<uint8_t, 4> axes{}; // lx, ly, rx, ry
        // A read's, from the song's press times (dev/run_log.h): the press
        // waiting when the frame's passes were checked, and what it saw change.
        bool hasUnread = false;
        uint32_t unread = 0u;
        uint8_t presses = 0u;
        std::array<Press, 16> press{};
    };

    // The log's text packed; none for a text that is not a log's, or that
    // would not come back byte for byte.
    std::optional<std::string> pack(const std::string &text);
    // And back; none for bytes that are not a packed log's.
    std::optional<std::string> unpack(const std::string &packed);

    // A packed log read from its start. `bytes` outlive it.
    class Reader
    {
    public:
        Reader(const uint8_t *bytes, size_t size);

        const std::string &header() const { return m_header; }
        // Entries in all, as it says.
        uint64_t count() const { return m_count; }
        // The next entry; false at the end, or where the bytes are wrong.
        bool next(Entry &out);
        bool bad() const { return m_bad; }

    private:
        struct Bytes
        {
            const uint8_t *at = nullptr, *end = nullptr;
        };
        uint64_t number(Bytes &from);
        // A column's next number, kNever past its end.
        uint64_t next(size_t column);
        void nextAxes();
        bool block();

        static constexpr size_t kColumns = 5;
        Bytes m_in;
        std::array<Bytes, kColumns> m_columns;
        uint64_t m_toPresses = UINT64_MAX;
        std::string m_header;
        float m_period = 0.0f;
        uint64_t m_count = 0u, m_read = 0u;
        uint32_t m_blockLeft = 0u;
        bool m_bad = false;

        bool m_lastPoll = false, m_polled = false;
        uint32_t m_ms = 0u;
        uint64_t m_turns = 0u, m_toButtons = 0u, m_toAxes = 0u;
        uint8_t m_axesChanged = 0u;
        Entry m_pad{false, 0u, 0u, {128u, 128u, 128u, 128u}};
    };
}
