#include "gameplay/engine/press_time.h"

#include "guest/beatmatch.h"
#include "hook.h"
#include "host/bindings.h"
#include "host/input.h"
#include "host/pad.h"
#include "settings/latency.h"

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
        using namespace input;

        constexpr uint32_t kNow = 0xa4u;           // BeatMatcher's
        constexpr uint32_t kLastHitMs = 0x94u;     // GuitarTrackWatcherImpl's: TryToHopo takes nothing at it
        constexpr uint32_t kChordDoneMs = 0x90u;   // and Swing ignores a press at it
        constexpr float kAheadMs = 100.0f;         // a press further either side of now is not this frame's
        constexpr float kBehindMs = 100.0f;

        // A pad-mode track's frets (config/beatmatch_controller.dta, joypad).
        constexpr uint16_t kJoypadFrets[5] = {pad::kL2, pad::kL1, pad::kR1, pad::kR2, pad::kCross};

        const Addresses *s_addresses = nullptr;
        uint64_t s_frame = 0; // BeatMatcher::Poll calls

        // Per guitar watcher: the frame each same-frame field was last set in,
        // and the last press's ms, which the next is never before.
        struct SameFrame
        {
            uint64_t hit = ~0ull, chord = ~0ull;
            float lastMs = -1.0e9f;
        };
        std::map<uint32_t, SameFrame> s_sameFrame;

        // The song time of the press `bit` made on `port`, as now counts it;
        // none to judge it on the frame's. One far from now is not this
        // frame's press (a stale change, a scripted P1 pad that skips the
        // host).
        bool pressMs(int port, uint16_t bit, float now, float &ms)
        {
            const float changed = changedMs(port, bit);
            if (std::isnan(changed))
                return false;
            ms = changed + clockShiftMs();
            return ms <= now + kAheadMs && ms >= now - kBehindMs;
        }

        // The original, with now the press's for the call.
        void judged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, PS2Runtime::RecompiledFunction original,
                    bool strum)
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
                const bool guitar = watcher.vtable() == s_addresses->guitarWatcherVtable;
                const int port = watcher.player();
                // A strum on no fret is slot -1.
                if (strum && guitar)
                {
                    float up = 0.0f, down = 0.0f;
                    const bool hasUp = pressMs(port, pad::kUp, now, up), hasDown = pressMs(port, pad::kDown, now, down);
                    own = hasUp || hasDown;
                    ms = hasUp && hasDown ? std::max(up, down) : hasUp ? up : down;
                }
                else if (slot >= 0 && slot < 5)
                    own = pressMs(port, guitar ? kActions[slot].button : kJoypadFrets[slot], now, ms);
            }
            if (!own)
            {
                original(rdram, ctx, runtime);
                return;
            }

            // GH2's same-frame fields, as they were.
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
            original(rdram, ctx, runtime);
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
                s_original = runtime.lookupFunction(address);
                runtime.replaceFunction(address, &run);
            }

        private:
            static void run(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
            {
                judged(rdram, ctx, runtime, s_original, Strum);
            }
            inline static PS2Runtime::RecompiledFunction s_original = nullptr;
        };

        struct SwingTag;
        struct FretDownTag;
        struct FretUpTag;
        struct NonStrumTag;
        struct PollTag;
        void onPoll(uint8_t *, R5900Context *, PS2Runtime *) { ++s_frame; }
        struct DtorTag;
        void onDtor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            s_sameFrame.erase(BeatMatcher(rdram, GPR_U32(ctx, 4)).swingWatcher());
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        Entry<SwingTag, true>::install(runtime, addresses.beatMatcherSwing);
        Entry<FretDownTag, false>::install(runtime, addresses.beatMatcherFretButtonDown);
        Entry<FretUpTag, false>::install(runtime, addresses.beatMatcherFretButtonUp);
        Entry<NonStrumTag, false>::install(runtime, addresses.beatMatcherNonStrumSwing);
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
    }
}
