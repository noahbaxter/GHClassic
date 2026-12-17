#pragma once

// The song's time at any SDL ns, not only at a frame: the song stream's mixed
// positions (synth.cpp's clock locks) fitted to a line over the last second.
// Song clock ms, before the latency shift.

#include <cstdint>
#include <optional>

namespace gh2::song_time
{
    // Only the song's stream counts; a venue plays others alongside. Game thread.
    void songStream(uint32_t streamEE);
    bool isSong(uint32_t streamEE);

    // Game thread, at each clock lock.
    void heard(uint32_t streamEE, uint64_t ns, float ms);

    // None until the stream has played a quarter second. Any thread.
    std::optional<double> at(uint64_t ns);

    // For dev/bot_live.cpp.
    inline void (*onHeard)(uint64_t ns, float ms) = nullptr;
}
