#pragma once

#include "addresses.h"

#include <cstdint>

class PS2Runtime;
struct R5900Context;

namespace gh2
{
    void installLatency(PS2Runtime &runtime, const Addresses &addresses);
    // The song clock's shift against its music, audio's. Game thread.
    float clockShiftMs();
    // SDL ns the highway's clock was last set, 0 if taken since. Game thread.
    uint64_t takePictureClockNs();
    // For dev/bot_live.cpp. Game thread.
    inline void (*onPictureClock)(uint64_t ns, float seconds) = nullptr;
}
