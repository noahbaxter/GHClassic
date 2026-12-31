#pragma once

#include "addresses.h"

#include <string>

class PS2Runtime;

namespace gh2
{
    // Whether the played part's track is the whole song: given by the custom
    // songs, which alone have any (custom/install.cpp).
    void setWholeMix(bool (*wholeMix)(const std::string &song));
    void installSustainRelease(PS2Runtime &runtime, const Addresses &addresses);
}
