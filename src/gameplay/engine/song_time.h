#pragma once

// The song's time at any moment on the computer's clock (SDL ns), not
// only at a game frame. GH2 reads its song clock once a frame, so a press
// was judged at the frame's time, up to a frame from when it happened, and
// a hitch judged it against a clock that stood still. This is the music's
// own position: the song stream's mixed positions (synth.cpp, each clock
// lock) fitted to a line over the last second, which the mix's ticks of a
// few ms do not jitter, read at any ns.
//
// In the song clock's ms, before any latency shift (settings/latency.cpp).

#include <cstdint>
#include <optional>

namespace gh2::song_time
{
    // The song's stream, from PlayerMatcher::GetSongMs (latency.cpp): its
    // positions alone are the song's. Game thread.
    void songStream(uint32_t streamEE);

    // A playing stream's position (ms) as mixed at SDL time `ns`. Game
    // thread, at each clock lock.
    void heard(uint32_t streamEE, uint64_t ns, float ms);

    // The song's ms at SDL time `ns`, from the positions so far; none until
    // the song's stream has played a quarter second. Any thread.
    std::optional<double> at(uint64_t ns);

    // Each of the song stream's positions as it comes, while set
    // (dev/bot_live.cpp, which fits its own line both sides of a press).
    inline void (*onHeard)(uint64_t ns, float ms) = nullptr;
}
