// Not GH2's rule: its stars are the score over the chart's base, and a chart
// under about 50 notes ends before the multiplier is up long enough for five.

#include "gameplay/engine/all_notes_stars.h"

#include "hook.h"
#include "ps2_runtime_macros.h"

namespace gh2
{
    namespace
    {
        const Addresses *s_addresses = nullptr;

        // GetNumStars of a player, or of a co-op band (Performer's), whose
        // percent is of both players' notes. The percent is cut to a whole
        // number, so 100 is every note of the song.
        template <uint32_t Addresses::*GetPercentHit>
        bool onGetNumStars(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            const auto percent = static_cast<int32_t>(runtime->callGuestFunction(rdram, ctx, s_addresses->*GetPercentHit, {args.a[0]}));
            args.restore(ctx);
            if (percent != 100)
                return false;
            SET_GPR_U32(ctx, 2, 5u);
            leave(ctx);
            return true;
        }

        struct PlayerTag;
        struct BandTag;
    }

    void installAllNotesStars(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        Override<PlayerTag>::install(runtime, addresses.playerGetNumStars, onGetNumStars<&Addresses::playerGetPercentHit>);
        Override<BandTag>::install(runtime, addresses.performerGetNumStars, onGetNumStars<&Addresses::performerGetPercentHit>);
    }
}
