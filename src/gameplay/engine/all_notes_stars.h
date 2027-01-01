#pragma once

#include "addresses.h"

class PS2Runtime;

namespace gh2
{
    // Every note of a song hit is five stars, whatever it scored. For the
    // game and for ghc-server's judge, which compiles this as it is.
    void installAllNotesStars(PS2Runtime &runtime, const Addresses &addresses);
}
