#pragma once

#include "guest/object.h"

namespace gh2::guest
{
    // StarPower, as Player makes it.
    struct StarPower : Object
    {
        enum State : int32_t
        {
            kNone,
            kPhraseMissed,
            kInPhrase,
            kCaptured,
        };

        using Object::Object;

        bool enabled() const { return get<uint32_t>(0x28u) != 0u; }
        bool active() const { return get<uint32_t>(0x2cu) != 0u; } // star power on
        void setActive(bool on) const { set<uint32_t>(0x2cu, on ? 1u : 0u); }
        float lastPolled() const { return get<float>(0x30u); } // the SongPos Poll last had, its tick first
        uint32_t track() const { return get<uint32_t>(0x48u); }
        bool whammying() const { return get<uint32_t>(0x4cu) != 0u; } // SetWhammyBar's, on a star sustain
        float whammyRate() const { return load<float>(rdram, get<uint32_t>(0x6cu) + 0xcu); } // bar per beat
        int32_t state() const { return get<int32_t>(0x58u); }
        void setState(State state) const { set<int32_t>(0x58u, state); }
        // The last gem Hit or MissOrPass took (UpdateLastSeenGem 0x11e9e0),
        // -1 from the ctor.
        int32_t lastSeen() const { return get<int32_t>(0x5cu); }
    };
}
