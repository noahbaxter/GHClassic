#include "gameplay/engine/long_charts.h"

#include "guest.h"
#include "hook.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <numeric>

namespace gh2
{
    namespace
    {
        // MidiReader::ReadEvent(BinStream &): the reader's +0x14 is the 480
        // and +0x12 the file's division. Only the constructor writes the two,
        // and only ReadEvent reads them. A division of 0 (retail trapped on
        // it) or one with its top bit set is left alone.
        struct ReadEventTag;
        void onReadEvent(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t reader = GPR_U32(ctx, 4);
            const int16_t perBeat = load<int16_t>(rdram, reader + 0x14u), division = load<int16_t>(rdram, reader + 0x12u);
            if (perBeat <= 0 || division <= 0)
                return;
            const int16_t both = static_cast<int16_t>(std::gcd(perBeat, division));
            store<int16_t>(rdram, reader + 0x14u, static_cast<int16_t>(perBeat / both));
            store<int16_t>(rdram, reader + 0x12u, static_cast<int16_t>(division / both));
        }
    }

    void installLongCharts(PS2Runtime &runtime, const Addresses &addresses)
    {
        EntryHook<ReadEventTag>::install(runtime, addresses.midiReaderReadEvent, onReadEvent);
    }
}
