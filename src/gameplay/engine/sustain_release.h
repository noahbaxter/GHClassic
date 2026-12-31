#pragma once

#include "addresses.h"

#include <string>

class PS2Runtime;

namespace gh2
{
    // Whether a song's audio is one file, the played part's track the whole
    // song: given by the custom songs, which alone have any (custom/install.cpp).
    void setOneStem(bool (*oneStem)(const std::string &song));
    void installSustainRelease(PS2Runtime &runtime, const Addresses &addresses);
}
