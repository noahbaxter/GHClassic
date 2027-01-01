#include "gameplay/engine/press_time.h"

#include "guest/beatmatch.h"
#include "hook.h"
#include "host/input.h"
#include "host/pad.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace gh2::press_time
{
    namespace
    {
        using guest::BeatMatcher;
        using guest::GuitarTrackWatcherImpl;

        constexpr uint32_t kNow = 0xa4u;           // BeatMatcher's
        constexpr uint32_t kLastHitMs = 0x94u;     // GuitarTrackWatcherImpl's
        constexpr uint32_t kChordDoneMs = 0x90u;
        constexpr float kFarMs = 1000.0f;          // further from now: a seek or restart

        // A pad-mode track's frets (config/beatmatch_controller.dta, joypad).
        constexpr uint16_t kJoypadFrets[5] = {pad::kL2, pad::kL1, pad::kR1, pad::kR2, pad::kCross};

        const Addresses *s_addresses = nullptr;
        uint64_t s_frame = 0;
        bool s_joypad = false;  // the BeatMatcher polling is a gamepad's
        bool s_atPress = false; // the checks run for a press, not the frame

        struct SameFrame
        {
            uint64_t hit = ~0ull, chord = ~0ull;
            float lastMs = -1.0e9f;
        };
        std::map<uint32_t, SameFrame> s_sameFrame;

        bool pressAt(int port, uint16_t bit, float now, float &ms)
        {
            const float at = pressMs(port, bit);
            if (std::isnan(at))
                return false;
            ms = at;
            return std::fabs(ms - now) <= kFarMs;
        }

        void judged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address,
                    PS2Runtime::RecompiledFunction original, bool strum)
        {
            const uint32_t matcher = GPR_U32(ctx, 4);
            const int slot = static_cast<int>(GPR_U32(ctx, 5));
            const BeatMatcher m(rdram, matcher);
            const GuitarTrackWatcherImpl watcher(rdram, m.swingWatcher());
            const float now = m.now();
            float ms = now;
            bool own = false;
            if (on && watcher.address)
            {
                const bool joypad = m.joypad();
                const int port = watcher.player();
                // A strum on no fret is slot -1.
                if (strum && !joypad)
                {
                    float up = 0.0f, down = 0.0f;
                    const bool hasUp = pressAt(port, pad::kUp, now, up), hasDown = pressAt(port, pad::kDown, now, down);
                    own = hasUp || hasDown;
                    ms = hasUp && hasDown ? std::max(up, down) : hasUp ? up : down;
                }
                else if (slot >= 0 && slot < 5)
                    own = pressAt(port, joypad ? kJoypadFrets[slot] : pad::kGuitarFrets[slot], now, ms);
            }
            if (!own)
            {
                original(rdram, ctx, runtime);
                return;
            }

            const bool guitar = watcher.vtable() == s_addresses->guitarWatcherVtable;
            SameFrame &same = s_sameFrame[watcher.address];
            ms = std::max(ms, same.lastMs);
            same.lastMs = ms;
            if (guitar)
            {
                if (same.hit == s_frame)
                    store<float>(rdram, watcher.address + kLastHitMs, ms);
                if (same.chord == s_frame)
                    store<float>(rdram, watcher.address + kChordDoneMs, ms);
            }
            const uint32_t hitWas = load<uint32_t>(rdram, watcher.address + kLastHitMs);
            const uint32_t chordWas = load<uint32_t>(rdram, watcher.address + kChordDoneMs);

            store<float>(rdram, matcher + kNow, ms);
            // What ran out before the press goes first, gems and waits, or it
            // would aim at one: the frame's checks may have stopped short of it.
            {
                const EntryArgs args(ctx);
                const uint32_t returnTo = GPR_U32(ctx, 31);
                s_atPress = true;
                const auto check = [&](uint32_t function)
                {
                    ctx->f[12] = ms;
                    runtime->callGuestFunction(rdram, ctx, function, {watcher.address});
                };
                check(s_addresses->trackWatcherCheckForPasses);
                if (guitar)
                {
                    check(s_addresses->guitarWatcherCheckForFretTimeout);
                    check(s_addresses->guitarWatcherCheckForHopoTimeout);
                }
                else
                    check(s_addresses->joypadWatcherCheckForChordTimeout);
                s_atPress = false;
                args.restore(ctx);
                SET_GPR_U32(ctx, 31, returnTo);
            }
            callOriginal(rdram, ctx, runtime, address, original);
            store<float>(rdram, matcher + kNow, now);

            if (guitar)
            {
                if (load<uint32_t>(rdram, watcher.address + kLastHitMs) != hitWas)
                    same.hit = s_frame;
                if (load<uint32_t>(rdram, watcher.address + kChordDoneMs) != chordWas)
                    same.chord = s_frame;
            }
        }

        template <typename Tag, bool Strum>
        struct Entry
        {
            static void install(PS2Runtime &runtime, uint32_t address)
            {
                s_address = address;
                replaceKeeping(runtime, address, &run, s_original);
            }

        private:
            static void run(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
            {
                judged(rdram, ctx, runtime, s_address, s_original, Strum);
            }
            inline static uint32_t s_address = 0u;
            inline static PS2Runtime::RecompiledFunction s_original = nullptr;
        };

        // How far every press of the watcher's player is known, one answer
        // for all of a poll's checks, as the run log holds one.
        float knownMs(const GuitarTrackWatcherImpl &watcher, float now)
        {
            static uint64_t frame = 0;
            static int player = -1;
            static float known = 0.0f;
            if (frame == s_frame && player == watcher.player())
                return known;
            uint16_t bits = s_joypad ? 0u : static_cast<uint16_t>(pad::kUp | pad::kDown);
            for (int slot = 0; slot < 5; ++slot)
                bits |= s_joypad ? kJoypadFrets[slot] : pad::kGuitarFrets[slot];
            frame = s_frame;
            player = watcher.player();
            return known = pressesKnownMs(player, bits, now);
        }

        // A watcher's check(float ms) each poll, held back to there.
        template <uint32_t Addresses::*At>
        struct Check
        {
            static void install(PS2Runtime &runtime, const Addresses &addresses)
            {
                replaceKeeping(runtime, addresses.*At, &run, s_original);
            }

        private:
            static void run(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
            {
                if (on && !s_atPress)
                    if (const float known = knownMs(GuitarTrackWatcherImpl(rdram, GPR_U32(ctx, 4)), ctx->f[12]); !std::isnan(known))
                        ctx->f[12] = std::min(ctx->f[12], known);
                s_original(rdram, ctx, runtime);
            }
            inline static PS2Runtime::RecompiledFunction s_original = nullptr;
        };

        struct SwingTag;
        struct FretDownTag;
        struct FretUpTag;
        struct NonStrumTag;
        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ++s_frame;
            s_joypad = BeatMatcher(rdram, GPR_U32(ctx, 4)).joypad();
        }
        struct DtorTag;
        void onDtor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            s_sameFrame.erase(BeatMatcher(rdram, GPR_U32(ctx, 4)).swingWatcher());
        }
        // A restart or a practice loop jumps the same watcher back, and the
        // last press before it would hold every press after it to its time.
        struct JumpTag;
        void onJump(uint8_t *, R5900Context *ctx, PS2Runtime *) { s_sameFrame.erase(GPR_U32(ctx, 4)); }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        Entry<SwingTag, true>::install(runtime, addresses.beatMatcherSwing);
        Entry<FretDownTag, false>::install(runtime, addresses.beatMatcherFretButtonDown);
        Entry<FretUpTag, false>::install(runtime, addresses.beatMatcherFretButtonUp);
        Entry<NonStrumTag, false>::install(runtime, addresses.beatMatcherNonStrumSwing);
        Check<&Addresses::trackWatcherCheckForPasses>::install(runtime, addresses);
        Check<&Addresses::guitarWatcherCheckForFretTimeout>::install(runtime, addresses);
        Check<&Addresses::guitarWatcherCheckForHopoTimeout>::install(runtime, addresses);
        Check<&Addresses::joypadWatcherCheckForChordTimeout>::install(runtime, addresses);
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
        EntryHook<JumpTag>::install(runtime, addresses.trackWatcherJump, onJump);
    }
}
