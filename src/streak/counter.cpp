// streak_counter: player 0's note streak on a small odometer under the score
// meter, as GH3 has (ui/dta/streak_counter.dta).
//
// It is the score's own odometer done again. The score's is BandScoreDisplay1,
// a scene of its own (hud/gen/score_display.milo) drawn as a member of the
// score meter's Group. Each HUD scene gets a copy of it, streak_counter, that
// draws streak_counter.milo, made from score_display.milo (counter_scene.cpp).
// The HUD feeds it the score each frame (BandScoreDisplay::SetScore); it
// shows the streak, and slides out from behind the shell when script says so
// and back in when it says not (counter_motion.cpp).

#include "streak/counter.h"

#include "disc/ark.h"
#include "dta.h"
#include "guest.h"
#include "hook.h"
#include "milo/layout.h"
#include "milo/milo.h"
#include "render/outline.h"
#include "script.h"
#include "streak/counter_motion.h"
#include "streak/counter_scene.h"

#include "ps2_runtime_macros.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace gh2
{
    namespace
    {
        using streak_counter::Counter;

        std::unordered_map<uint32_t, Counter> s_counters;
        const Addresses *s_addresses = nullptr;

        // Where a BandScoreDisplay's Hmx::Object, a virtual base, sits: script
        // hands over that, SetScore takes the display (seen in game, 0x250
        // apart; its player is at +0x248, HudPanel::Poll 0x12bf6c).
        constexpr uint32_t kDisplayObject = 0x250u;
        // Its wheels and Mats (SyncScore, 0x291b20): its display meshes and
        // digit Mats, vectors of 12-byte ObjPtrs, the object at +8.
        constexpr uint32_t kMeshes = 0x214u, kDigitMats = 0x228u;

        uint32_t displayOf(const script::Call &call)
        {
            const uint32_t object = call.object(1);
            return object > kDisplayObject ? object - kDisplayObject : 0u;
        }

        // {ghc_streak_counter <display> <count> <out> <full combo>}
        script::Node streakCounter(const script::Call &call)
        {
            if (const uint32_t display = displayOf(call))
            {
                Counter &counter = s_counters[display];
                counter.streak = static_cast<int32_t>(call.number(2));
                counter.shown = call.number(3) != 0.0f;
                counter.run = call.size() > 4 ? static_cast<int>(call.number(4)) : 0;
            }
            return {};
        }

        // {ghc_streak_counter_place <display> <x> <y> <z> <drop>}: where it
        // rests, in its parent's space, and how far below that it hides.
        script::Node streakCounterPlace(const script::Call &call)
        {
            const uint32_t display = displayOf(call);
            if (!display || call.size() < 6)
                return {};
            Counter &counter = s_counters[display];
            for (int axis = 0; axis < 3; ++axis)
                counter.at[axis] = call.number(2 + axis);
            counter.drop = call.number(5);
            counter.placed = true;
            return {};
        }

        // {ghc_streak_counter_icon <display> <streak_icon.mat> <streak_icon.tex>
        // <streak_icon_1.tex> <streak_icon_2.tex> <streak_icon_3.tex>}. A Mat
        // as script finds it is the RndMat a display keeps.
        script::Node streakCounterIcon(const script::Call &call)
        {
            if (const uint32_t display = displayOf(call); display && call.size() > 6)
            {
                Counter &counter = s_counters[display];
                counter.icon = call.object(2);
                for (int n = 0; n < 4; ++n)
                    counter.iconTex[n] = call.object(3 + n);
            }
            return {};
        }

        // {ghc_streak_counter_digit <display> <wheel> <digit> <streak_w<wheel>_<digit>.mat>},
        // its digit given a black ring (render/outline.h), so it reads
        // against the wheel's grey whatever it is tinted: black stays black
        // under the full combo's purple. 4 texels of a wheel picture's 64.
        constexpr outline::Border kDigitRing = {0xff000000u, 4.0f / 64.0f};
        script::Node streakCounterDigit(const script::Call &call)
        {
            const uint32_t display = displayOf(call);
            const auto wheel = static_cast<size_t>(call.number(2)), digit = static_cast<size_t>(call.number(3));
            const uint32_t mat = call.object(4);
            if (display && wheel < streak_counter::kWheels && digit <= 9u)
                s_counters[display].digits[wheel][digit] = mat;
            if (const uint32_t tex = mat ? load<uint32_t>(call.rdram, mat + ::milo::mat::kDiffuseTex) : 0u)
                outline::set(tex, kDigitRing);
            return {};
        }

        // The HUD gives each score display its player's score a frame: a
        // counter takes its streak instead, and moves.
        struct SetScoreTag;
        void onSetScore(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const auto it = s_counters.find(GPR_U32(ctx, 4));
            if (it == s_counters.end())
                return;
            const EntryArgs args(ctx);
            streak_counter::step(rdram, ctx, runtime, *s_addresses, it->first, it->second);
            args.restore(ctx);
            SET_GPR_U32(ctx, 5, static_cast<uint32_t>(it->second.showing));
        }

        // A counter's wheel (SyncScore sets them from the right, the ones
        // at count - 1, then the blank Mat on the rest): each wheel with its
        // own digit Mats, the blanks as zeros, and the first the icon until a
        // streak of 1000 puts a digit there. A new digit turns in.
        struct SetDigitMatTag;
        void onSetDigitMat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t display = GPR_U32(ctx, 4);
            const auto it = s_counters.find(display);
            const uint32_t which = GPR_U32(ctx, 5), mat = GPR_U32(ctx, 6);
            if (it == s_counters.end() || !it->second.icon || which >= streak_counter::kWheels)
                return;
            Counter &counter = it->second;
            const uint32_t digits = load<uint32_t>(rdram, display + kDigitMats);
            int digit = -1;
            for (int n = 0; n <= 9; ++n)
                if (load<uint32_t>(rdram, digits + 12u * static_cast<uint32_t>(n) + 8u) == mat)
                    digit = n;
            const uint32_t now = digit < 0 && which == 0u ? counter.icon
                                                          : counter.digits[which][static_cast<size_t>(std::max(digit, 0))];
            if (!now)
                return;
            SET_GPR_U32(ctx, 6, now);
            if (now == counter.wheels[which].mat)
                return;
            // The first it shows, and the icon, are there at once.
            const bool atOnce = counter.wheels[which].mat == 0u || now == counter.icon;
            const uint32_t mesh = load<uint32_t>(rdram, load<uint32_t>(rdram, display + kMeshes) + 12u * which + 8u);
            streak_counter::turnTo(rdram, counter.wheels[which], now, mesh, atOnce, which + 1u == streak_counter::kWheels);
        }

        struct HudEnterTag;
        void onHudEnter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            s_counters.clear();
            script::run(rdram, ctx, runtime, "{streak_counter_enter}");
            args.restore(ctx);
        }

        // A restart, which leaves the HUD up: no streak, each counter in
        // behind its shell at once, not sliding there as the song begins.
        struct HudResetTag;
        void onHudReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            for (auto &[display, counter] : s_counters)
            {
                counter.streak = counter.showing = counter.run = 0;
                counter.shown = false;
                counter.out = 0.0f;
            }
            script::run(rdram, ctx, runtime, "{streak_counter_clear}");
            args.restore(ctx);
        }
    }

    void installStreakCounter(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::runWhenUiReady(kStreakCounterDta);
        script::addCommand("ghc_streak_counter", streakCounter);
        script::addCommand("ghc_streak_counter_place", streakCounterPlace);
        script::addCommand("ghc_streak_counter_icon", streakCounterIcon);
        script::addCommand("ghc_streak_counter_digit", streakCounterDigit);
        EntryHook<HudEnterTag>::install(runtime, addresses.hudPanelEnter, onHudEnter);
        EntryHook<HudResetTag>::install(runtime, addresses.hudPanelReset, onHudReset);
        EntryHook<SetScoreTag>::install(runtime, addresses.bandScoreDisplaySetScore, onSetScore);
        EntryHook<SetDigitMatTag>::install(runtime, addresses.bandScoreDisplaySetDigitMat, onSetDigitMat);
        ark::addMade(streak_counter::kScenePath, streak_counter::makeScene);
        // Every disc's HUD scenes: a career's song has its own game's.
        for (size_t disc = 0u; disc < ark::discs(); ++disc)
            for (const std::string &path : ark::paths(disc, "hud/gen/"))
                if (path.ends_with(".milo_ps2"))
                    ark::addFix(disc, path, [](std::vector<uint8_t> &file)
                                {
                                    auto scene = milo::read(file);
                                    if (!scene)
                                        return;
                                    if (streak_counter::addCounter(*scene))
                                        file = milo::write(*scene);
                                });
    }
}
