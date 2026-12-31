#include "gameplay/engine/tally.h"

#include "gameplay/engine/hit_offset.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "settings/settings.h"

#include <algorithm>

namespace gh2::tally
{
    namespace
    {
        using namespace tiers;
        constexpr int kPlayers = 2;
        Tally s_tally[kPlayers];
        int32_t s_ended[kPlayers] = {-1, -1}; // the sustain last judged
        const Addresses *s_addresses = nullptr;

        bool isPlayer(int player) { return player >= 0 && player < kPlayers; }

        // The watcher each player's presses go to (BeatMatcher's): GH2 also
        // runs the other part's watcher, unplayed, under player 0.
        uint32_t s_played[kPlayers] = {};
        int playerOf(const guest::TrackWatcherImpl &watcher)
        {
            const int p = watcher.player();
            return isPlayer(p) && s_played[p] == watcher.address ? p : -1;
        }
        // Whose gem that is to tally, -1 for one outside practice's sections.
        int playerOf(const guest::TrackWatcherImpl &watcher, int32_t gem)
        {
            return hit_offset::isPlayed && !hit_offset::isPlayed(watcher.gems()[gem].tick()) ? -1 : playerOf(watcher);
        }

        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::BeatMatcher matcher(rdram, GPR_U32(ctx, 4));
            const guest::TrackWatcherImpl watcher(rdram, matcher.swingWatcher());
            if (!watcher.address || !isPlayer(watcher.player()))
                return;
            const uint32_t vtable = watcher.vtable();
            if (vtable == s_addresses->guitarWatcherVtable || vtable == s_addresses->joypadWatcherVtable)
                s_played[watcher.player()] = watcher.address;
        }

        // TrackWatcherImpl::OnPass(float ms, int gem): a note gone by unplayed.
        struct PassTag;
        void onPass(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const auto gem = static_cast<int32_t>(GPR_U32(ctx, 5));
            const int player = playerOf(watcher, gem);
            count(player, kMissed);
            if (player >= 0 && !watcher.gems()[gem].noSustain())
                s_tally[player].sustain(0.0);
        }

        // TrackWatcherImpl::SendReleaseGem(float ms, int gem, float ms left):
        // a sustain let go, early when more is left than counts as its end.
        struct ReleaseTag;
        void onRelease(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const auto gem = static_cast<int32_t>(GPR_U32(ctx, 5));
            const int player = playerOf(watcher, gem);
            if (player < 0)
                return;
            if (watcher.gems()[gem].noSustain())
                return;
            s_ended[player] = gem;
            const float left = ctx->f[13], length = watcher.gems()[gem].lengthMs();
            const bool early = left > static_cast<float>(settings::get(settings::kSustainReleaseMs));
            s_tally[player].sustain(early && length > 0.0f ? std::clamp(1.0f - left / length, 0.0f, 1.0f) : 1.0f);
            count(player, early ? kDropped : kHeld);
        }

        // CheckForSustainedNoteTimeout: a sustain that runs out held ends
        // here without a release.
        PS2Runtime::RecompiledFunction s_timeout = nullptr;
        void timeout(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const int32_t held = watcher.sustained();
            callOriginal(rdram, ctx, runtime, s_addresses->trackWatcherSustainTimeout, s_timeout);
            const int player = held >= 0 ? playerOf(watcher, held) : -1;
            if (held >= 0 && watcher.sustained() != held && player >= 0 && s_ended[player] != held &&
                !watcher.gems()[held].noSustain())
            {
                s_ended[player] = held;
                s_tally[player].sustain(1.0);
                count(player, kHeld);
            }
        }
    }

    Tally of(int player)
    {
        return isPlayer(player) ? s_tally[player] : Tally{};
    }

    int playerOf(uint8_t *rdram, uint32_t watcher)
    {
        return playerOf(guest::TrackWatcherImpl(rdram, watcher));
    }

    void start()
    {
        for (int p = 0; p < kPlayers; ++p)
        {
            s_tally[p] = {};
            s_ended[p] = -1;
        }
    }

    void hit(int player, float offsetMs)
    {
        if (!isPlayer(player))
            return;
        s_tally[player].hit(offsetMs);
        if (onLabel)
            onLabel(player, tiers::of(offsetMs), offsetMs);
    }

    void count(int player, Label label)
    {
        if (!isPlayer(player))
            return;
        ++s_tally[player].counts[label];
        if (onLabel)
            onLabel(player, label, 0.0f);
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        hit_offset::onOffset = hit;
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<PassTag>::install(runtime, addresses.trackWatcherOnPass, onPass);
        EntryHook<ReleaseTag>::install(runtime, addresses.trackWatcherSendReleaseGem, onRelease);
        replaceKeeping(runtime, addresses.trackWatcherSustainTimeout, timeout, s_timeout);
    }
}
