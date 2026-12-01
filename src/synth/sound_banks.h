#pragma once

// The menus' sounds and a song's loaded at once.
//
// The game has one set of sound banks at a time: 2 MB of sound RAM holds no
// more, and the menus' bank is loaded over a song's first, in its slot, and
// the song's over it. So a song could not load behind the menus with their
// sounds still there. Here the menus' has a slot of its own, and sound RAM
// (Spu::kRamBytes) is as large as both need.

class PS2Runtime;

namespace gh2
{
    struct Addresses;

    namespace synth
    {
        void installSoundBanks(PS2Runtime &runtime, const Addresses &addresses);
    }
}
