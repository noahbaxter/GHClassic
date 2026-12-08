// GH1's player (Player, StarPower, retail GH1 0x116580 on): GH2's with
// these differences, each put back here.
//
// - A bad strum (an overstrum or wrong fret) while a star phrase's first
//   gem is in the window loses the phrase, even if the gem is then hit.
//   GH2 lets that one gem off, so hitting it still starts the phrase
//   (Player::Penalize, retail 0x1166f0).
// - A miss whose gem is more than 500 ms ahead goes to star power as the
//   gem before it, which star power has seen already, so a strum in the gap
//   before a phrase does not lose it (Penalize, retail 0x116720). GH2 has
//   no such rule.
// - Star power ignores a gem at or before the last one it took, hit or
//   missed, and a hit while star power is on counts as a miss for its
//   phrase (StarPower::Hit, MissOrPass, retail 0x11c390 0x11c700). GH2
//   takes every gem, and on a hit while star power is on loses the phrase
//   without ending it at its last gem. With star_power_overlap, a hit
//   while star power is on is left to it (star_power_overlap.cpp).
// - A hit scores at the multiplier from before it, so the 10th, 20th and
//   30th gem of a streak score one multiplier lower than in GH2
//   (Player::Hit, retail 0x116580: the points before UpdateMultiplier).
//
// Retail GH1 starts a phrase only on its first gem, and puts the first gem
// at or past a phrase's end in the next phrase, as GH2 does
// (SongDB::SetupStarpower, retail 0x10c3a4). The Sep 2005 prototype tracked
// a phrase from any of its gems and left that gem in no phrase.

#include "gameplay/engine/gh1/gh1.h"

#include "guest/beatmatch.h"
#include "guest/star_power.h"
#include "hook.h"
#include "settings/settings.h"

#include "ps2_runtime_macros.h"

namespace gh2::gh1_rules
{
    namespace
    {
        using guest::GameGem;
        using guest::StarPower;
        using guest::Vector;

        const Addresses *s_addresses = nullptr;

        // The time Player::Penalize was given, for onIsStarPhraseStart.
        float s_penalizeMs = 0.0f;

        struct PenalizeTag;
        void onPenalize(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            s_penalizeMs = ctx->f[12];
        }

        // GH1 lets no phrase's first gem off: Penalize always passes the gem
        // on to MissOrPass, and Pass leaves it there. Penalize hands it the
        // gem before instead when the missed gem is more than 500 ms ahead.
        // MissOrPass (0x1117dc) takes its gem from $s4, which Penalize does
        // not read again.
        struct IsStarPhraseStartTag;
        bool onIsStarPhraseStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t ra = GPR_U32(ctx, 31);
            if (ra != s_addresses->penalizeAsksStarPhraseStart && ra != s_addresses->passAsksStarPhraseStart)
                return false;
            if (ra == s_addresses->penalizeAsksStarPhraseStart)
            {
                const uint32_t db = GPR_U32(ctx, 4), track = GPR_U32(ctx, 5);
                const int32_t gem = static_cast<int32_t>(GPR_U32(ctx, 6));
                if (gem != -1)
                {
                    runtime->callGuestFunction(rdram, ctx, s_addresses->songDbGetGems, {db, track});
                    const Vector<GameGem> gems(rdram, GPR_U32(ctx, 2));
                    if (gem < gems.size() && gems[gem].ms() - s_penalizeMs > 500.0f)
                        SET_GPR_U32(ctx, 20, static_cast<uint32_t>(gem - 1));
                }
            }
            SET_GPR_U32(ctx, 2, 0u);
            leave(ctx);
            return true;
        }

        // GH1 adds points at the multiplier Player last worked out, before
        // this hit's streak. Only set under GH1's.
        uint32_t s_hitPlayer = 0u;
        uint32_t s_hitMultiplier = 0u;

        struct PlayerHitTag;
        void onPlayerHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            s_hitPlayer = 0u; // so the call below is the original's
            const EntryArgs args(ctx);
            runtime->callGuestFunction(rdram, ctx, s_addresses->performerGetMultiplier, {args.a[0]});
            s_hitMultiplier = GPR_U32(ctx, 2);
            s_hitPlayer = args.a[0];
            args.restore(ctx);
        }

        struct PlayerPollTag;
        void onPlayerPoll(uint8_t *, R5900Context *, PS2Runtime *)
        {
            s_hitPlayer = 0u;
        }

        struct GetMultiplierTag;
        bool onGetMultiplier(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 4) != s_hitPlayer)
                return false;
            SET_GPR_U32(ctx, 2, s_hitMultiplier);
            leave(ctx);
            return true;
        }

        // Player::Hit calls StarPower::Hit last, after the hit's points are
        // in, so it also lets go of the multiplier onPlayerHit held. A gem
        // star power has seen already is ignored; a hit while star power is
        // on goes to MissOrPass, as a miss would. Else GH2's: a phrase's first
        // gem starts it, its last wins it.
        struct StarPowerHitTag;
        bool onStarPowerHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            s_hitPlayer = 0u;
            const StarPower star(rdram, GPR_U32(ctx, 4));
            const int32_t gem = static_cast<int32_t>(GPR_U32(ctx, 5));
            if (!star.enabled())
                return false;
            if (gem <= star.lastSeen())
            {
                leave(ctx);
                return true;
            }
            if (star.active() && !settings::get(settings::kStarPowerOverlap))
            {
                runtime->callGuestFunction(rdram, ctx, s_addresses->starPowerMissOrPass,
                                           {star.address, static_cast<uint32_t>(gem)});
                leave(ctx);
                return true;
            }
            return false;
        }

        // A gem star power has seen already is ignored, -1 among them. Else
        // GH2's: out of a phrase, nothing tracked; a phrase's first gem, or
        // any of one being tracked, loses it; its last gem ends it.
        struct MissOrPassTag;
        bool onMissOrPass(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const StarPower star(rdram, GPR_U32(ctx, 4));
            if (!star.enabled() || static_cast<int32_t>(GPR_U32(ctx, 5)) > star.lastSeen())
                return false;
            leave(ctx);
            return true;
        }
    }

    void installStarPower(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        EntryHook<PenalizeTag>::install(runtime, addresses.playerPenalize, gh1Only<onPenalize>);
        Override<IsStarPhraseStartTag>::install(runtime, addresses.songDbIsStarPhraseStart, gh1Only<onIsStarPhraseStart>);
        EntryHook<PlayerHitTag>::install(runtime, addresses.playerHit, gh1Only<onPlayerHit>);
        EntryHook<PlayerPollTag>::install(runtime, addresses.playerPoll, onPlayerPoll);
        Override<GetMultiplierTag>::install(runtime, addresses.performerGetMultiplier, gh1Only<onGetMultiplier>);
        Override<StarPowerHitTag>::install(runtime, addresses.starPowerHit, gh1Only<onStarPowerHit>);
        Override<MissOrPassTag>::install(runtime, addresses.starPowerMissOrPass, gh1Only<onMissOrPass>);
    }
}
