// A strum or press outside the song's notes costs nothing: before the first
// gem's window opens, or once the last gem is hit or passed. Retail takes it
// as an overstrum there too (TrackWatcherImpl::OnMiss, 0x249338), so a full
// combo could lose its streak, and a song won its rock meter, after the last
// note. Both engines and every controller miss through OnMiss; a gem passed
// goes through OnPass, so a missed note still counts.

#include "gameplay/engine/stray_strums.h"

#include "guest/beatmatch.h"
#include "hook.h"
#include "ps2_runtime_macros.h"

namespace gh2
{
    namespace
    {
        // TrackWatcherImpl::OnMiss(float ms, int slot, int gem).
        struct OnMissTag;
        bool onMiss(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const guest::GameGemList gems = watcher.gems();
            int first = 0, last = gems.size() - 1;
            while (first <= last && !watcher.mine(first))
                ++first;
            while (last >= first && !watcher.mine(last))
                --last;
            if (first > last)
                return false;
            const bool before = ctx->f[12] + watcher.sync() < gems[first].ms() - watcher.slop();
            const bool after = watcher.played(last) || watcher.lastPassed() >= last;
            if (!before && !after)
                return false;
            leave(ctx);
            return true;
        }
    }

    void installStrayStrums(PS2Runtime &runtime, const Addresses &addresses)
    {
        Override<OnMissTag>::install(runtime, addresses.trackWatcherOnMiss, onMiss);
    }
}
