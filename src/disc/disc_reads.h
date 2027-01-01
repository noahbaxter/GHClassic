#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

// Disc reads on a thread of their own, so a drive that takes its time (asleep,
// busy, failing) never holds the game thread: the game plays on from what it
// has buffered and polls, as it does on a PS2.
namespace gh2::disc_reads
{
    // Bytes of a part from an offset; returns how many it gave. Called on the
    // reads' thread.
    using Read = std::function<size_t(uint64_t offset, uint8_t *to, size_t size)>;

    // One read at a time. Returns once it is done or a few ms have gone,
    // whichever is first.
    void start(uint32_t part, const Read &read, uint64_t offset, uint8_t *to, size_t size);
    // Whether it is done, after at most a ms, as a load polls it in a loop.
    bool done();

    // The game buffers about a second of music, and drives have been seen to
    // stop for three. So these are read whole into memory while the game reads
    // nothing, and start() copies from there. The crowd's too, as one of its
    // reads held up holds up the song's. The last of each stays.
    enum class Keep
    {
        Song,
        Crowd,
    };
    void keep(Keep what, uint32_t part, const Read &read, uint64_t offset, size_t size);

    // For tests: from now on a read takes this much longer, once every so
    // many bytes. 0 ms for none.
    void slow(int ms, size_t every);
}
