// libpad's scePadRead, answered from the host's seats.
//
// The upstream stub reads through its override state when one is set. That
// state answers every port, so it is set before each port's read: port N
// reads seat N (input.h), and a port with no seat to it reads as unplugged.
//
// Port 0 is a RedOctane guitar. GH2's config/gen/joypad.dtb classifies
//     ro_guitar  (detect (type kJoypadAnalog) (button kPad_DLeft))
// so the guitar is an analog pad with no motors that holds D-Left forever.
// With motors reported it reads as kJoypadDualShock, takes the joypad fret
// layout, and green no longer confirms in menus.

#include "host/pad.h"
#include "script.h"

#include "dev/run_log.h"
#include "dev/timing.h"
#include "gameplay/engine/song_time.h"
#include "guest.h"
#include "hook.h"
#include "host/bindings.h"
#include "host/input.h"
#include "host/log.h"
#include "host/song_log.h"
#include "milo/layout.h"
#include "online/discord_status.h"
#include "settings/latency.h"
#include "ui/run_overlay.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

#include <array>
#include <atomic>
#include <bit>
#include <limits>
#include <set>
#include <string>

namespace ps2_stubs
{
    void setPadOverrideState(uint16_t buttons, uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry);
    void scePadRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
}

namespace gh2
{
    namespace
    {
        std::atomic<uint16_t> s_scripted{0}; // a scenario's presses on P1's port
        std::atomic<uint64_t> s_scriptedAt{0}; // --timing: when a scripted press was set
        std::atomic<uint8_t> s_scriptedLy{255}; // the left stick's Y a script pushes up to, the whammy
        uint32_t s_taken[kSeats]{};
        uint16_t s_shown[kSeats]{};
        std::array<float, 16> s_changedMs[kSeats]; // NaN from installPad
        uint32_t s_reads[kSeats]{};                // and the read each bit last changed at
        std::array<uint32_t, 16> s_changedRead[kSeats]{};

        float songMs(uint64_t ns)
        {
            const auto ms = song_time::at(ns);
            return ms ? static_cast<float>(*ms) : std::numeric_limits<float>::quiet_NaN();
        }

        bool stale(uint64_t ns) { return ns + 1000000000ull <= SDL_GetTicksNS(); }

        // The game reads held buttons once a frame, so a read takes queued
        // changes in order, stopping before one that flips a bit again: a
        // press let go inside a hitch still lands, a read later.
        uint16_t take(int port, const HostPad &pad)
        {
            uint32_t &taken = s_taken[port];
            ++s_reads[port];
            if (pad.changeCount - taken > HostPad::kChanges) // fallen that far behind, or input reopened
                taken = pad.changeCount - std::min(pad.changeCount, HostPad::kChanges);
            uint16_t shown = s_shown[port], changed = 0;
            for (; taken != pad.changeCount; ++taken)
            {
                const HostPad::Change &change = pad.changes[taken % HostPad::kChanges];
                const uint16_t flips = static_cast<uint16_t>(change.pressed ^ shown);
                if ((flips & changed) && !stale(change.ns))
                    break;
                changed |= flips;
                shown = change.pressed;
                for (size_t bit = 0; bit < 16u; ++bit)
                    if ((flips >> bit) & 1u)
                    {
                        s_changedMs[port][bit] = songMs(change.ns);
                        s_changedRead[port][bit] = s_reads[port];
                    }
            }
            return s_shown[port] = shown;
        }

        // --timing: a press this read is the first to see, the player's or
        // a script's.
        void timePress(const HostPad &pad)
        {
            static uint32_t seenCount = 0;
            static uint64_t seenScripted = 0;
            timing::padRead();
            const uint64_t now = timing::now(), scriptedAt = s_scriptedAt.load(std::memory_order_relaxed);
            if (pad.pressCount != seenCount)
            {
                timing::span(timing::kPollToRead, pad.pressPollNs, now);
                timing::pressRead(pad.pressEventNs, now);
            }
            else if (scriptedAt != seenScripted)
            {
                timing::pressRead(scriptedAt, now);
            }
            seenCount = pad.pressCount;
            seenScripted = scriptedAt;
        }

        void padRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t returnTo = GPR_U32(ctx, 31);
            const int port = static_cast<int>(getRegU32(ctx, 4));
            if (port >= 0 && port < kSeats && seatPlugged(port))
            {
                // Its seat's guitar, idle until a device sits in it; a
                // gamepad in a song lets go of D-Left, so GH2 reads it as
                // the analog pad it is and plays it as one.
                const HostPad pad = hostPad(port);
                uint16_t pressed = static_cast<uint16_t>(take(port, pad) | (pad.joypad ? 0u : pad::kLeft));
                if (port == 0)
                {
                    if (timing::on())
                        timePress(pad);
                    pressed |= s_scripted.load(std::memory_order_relaxed);
                }
                // The stub wants buttons active low.
                uint8_t ly = std::min(pad.ly, s_scriptedLy.load(std::memory_order_relaxed));
                uint8_t lx = pad.lx, rx = pad.rx, ry = pad.ry;
                run_log::pad(port, pressed, lx, ly, rx, ry);
                // What this read saw change, at the times it was judged by.
                for (uint16_t bit = 0; bit < 16u; ++bit)
                {
                    const float ms = changedMs(port, static_cast<uint16_t>(1u << bit));
                    if (!std::isnan(ms))
                        run_log::press(port, bit, ms + clockShiftMs());
                }
                ps2_stubs::setPadOverrideState(static_cast<uint16_t>(~pressed), lx, ly, rx, ry);
                ps2_stubs::scePadRead(rdram, ctx, runtime);
            }
            else
            {
                setReturnS32(ctx, 0);
            }
            ctx->pc = returnTo;
        }

        // scePadInfoAct(port, slot, actno, term): no actuators, on any port.
        void padInfoAct(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            setReturnS32(ctx, 0);
            ctx->pc = GPR_U32(ctx, 31);
        }
    }

    float changedMs(int port, uint16_t bit)
    {
        const size_t at = static_cast<size_t>(std::countr_zero(bit));
        if (port < 0 || port >= kSeats || bit == 0u || s_changedRead[port][at] != s_reads[port])
            return std::numeric_limits<float>::quiet_NaN();
        return s_changedMs[port][at];
    }

    float pressMs(int port, uint16_t bit)
    {
        if (run_log::feeding())
            return port == 0 ? run_log::fedPressMs(bit) : std::numeric_limits<float>::quiet_NaN();
        const float ms = changedMs(port, bit);
        return std::isnan(ms) ? ms : ms + clockShiftMs();
    }

    float pressesKnownMs(int port, uint16_t bits, float now)
    {
        float first = std::numeric_limits<float>::quiet_NaN();
        if (port < 0 || port >= kSeats)
            return first;
        if (run_log::feeding())
            return port == 0 ? run_log::fedUnreadMs() : first;
        const HostPad pad = hostPad(port);
        uint16_t shown = s_shown[port];
        for (uint32_t n = s_taken[port]; n != pad.changeCount && pad.changeCount - n <= HostPad::kChanges; ++n)
        {
            const HostPad::Change &change = pad.changes[n % HostPad::kChanges];
            // Let go too: a pull-off is played by it.
            if (((change.pressed ^ shown) & bits) && !stale(change.ns))
                first = std::fmin(first, songMs(change.ns));
            shown = change.pressed;
        }
        // The frame's clock runs ahead of the presses', so one still to come
        // before the read can be earlier than the frame.
        constexpr float kMostMs = 50.0f; // passes wait no longer than this
        if (!std::isnan(first))
            first += clockShiftMs();
        const float polled = songMs(pad.polledNs) + clockShiftMs();
        if (polled < now)
            first = std::fmin(first, std::max(polled, now - kMostMs));
        run_log::unread(port, first);
        return first;
    }

    uint16_t buttonsDown()
    {
        uint16_t down = s_scripted.load(std::memory_order_relaxed);
        for (int seat = 0; seat < kSeats; ++seat)
            down |= hostPad(seat).pressed;
        return down;
    }

    uint16_t padButton(const std::string &name)
    {
        if (name == "up" || name == "down")
            return input::kActions[name == "up" ? input::kStrumUp : input::kStrumDown].button;
        if (name == "left" || name == "right")
            return name == "left" ? pad::kLeft : pad::kRight;
        // fret1 to fret5 by where they are on the neck, as the help bar names
        // them, whatever colour each is.
        constexpr input::Action kFrets[] = {input::kGreen, input::kRed, input::kYellow, input::kBlue, input::kOrange};
        if (name.size() == 5 && name.compare(0, 4, "fret") == 0 && name[4] >= '1' && name[4] <= '5')
            return input::kActions[kFrets[name[4] - '1']].button;
        for (const input::ActionInfo &action : input::kActions)
            if (name == action.name)
                return action.button;
        return 0u;
    }

    namespace
    {
        // {pad_held up|down|left|right|fret1..fret5|<fret colour>}: 1 while that is held,
        // for menus that repeat on a hold. The UI gets only presses, and
        // gets blue and orange both as kPad_Square.
        script::Node padHeld(const script::Call &call)
        {
            // {pad_held whammy}: 1 while P1's whammy is past halfway.
            if (call.symbol(1) == "whammy")
                return {hostPad().ly < 0x40 ? 1u : 0u, script::kInt};
            const uint16_t bit = padButton(call.symbol(1));
            const uint16_t pressed = hostPad().pressed | s_scripted.load(std::memory_order_relaxed);
            return {bit != 0u && (pressed & bit) != 0u ? 1u : 0u, script::kInt};
        }

        // {seat_has <seat> <device>}: 1 while that seat reads that device, a
        // scenario's (device <name>) or a real one as the log names it.
        script::Node seatHasCommand(const script::Call &call)
        {
            return {seatHas(static_cast<int>(call.number(1)), call.symbol(2)) ? 1u : 0u, script::kInt};
        }

        // A song's screens, by name, for the keyboard's keys in it (input.h):
        // the two it is played on, the two pause menus and the breakdown;
        // and the splash.
        struct GotoScreenTag;
        void onGotoScreen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t screen = GPR_U32(ctx, 5);
            const uint32_t text = screen != 0u ? load<uint32_t>(rdram, screen + milo::object::kName) : 0u;
            const std::string name = text != 0u ? reinterpret_cast<const char *>(getMemPtr(rdram, text)) : "";
            log::screen(name.c_str());
            song_log::screen(rdram, ctx, runtime, name);
            run_log::screen(name);
            discord_status::screen(rdram, ctx, runtime, name);
            run_overlay::screen(name);
            songScreen(name == "game_screen" || name == "practice_game_screen" ||
                               name == "ghc_practice_again_screen"
                           ? SongScreen::kPlaying
                       : name == "pause_screen" || name == "pract_pause_screen" ? SongScreen::kPaused
                       : name == "endgame_stats_screen"                         ? SongScreen::kBreakdown
                       : name == "splash_screen"                                ? SongScreen::kSplash
                                                                                : SongScreen::kOther);
            // Practice draws no venue, which holds the seats in a song
            // (native_rnd.cpp), so its song's own screens do, from its
            // loading on: GH2's and ours, its pause settings' twins among
            // them (ui/dta/pause_settings.dta).
            static const std::set<std::string> kPractice = {
                "practice_loading_screen",     "practice_game_screen",      "pract_pause_screen",
                "practice_pause_controller_screen", "ghc_practice_again_screen", "ghc_practice_settings_screen",
                "ghc_practice_options_screen", "ghc_practice_audio_screen", "ghc_practice_video_screen",
                "ghc_practice_highway_screen", "ghc_practice_hud_screen",
                "ghc_practice_controllers_screen", "ghc_practice_lag_screen",
                "ghc_practice_section_screen"};
            practicing(kPractice.count(name) != 0u);
        }
    }

    void installPad(PS2Runtime &runtime, const Addresses &addresses)
    {
        for (auto &port : s_changedMs)
            port.fill(std::numeric_limits<float>::quiet_NaN());
        script::addCommand("pad_held", padHeld);
        script::addCommand("seat_has", seatHasCommand);
        // {practice_steps}: the arrows' steps of practice's speed since last
        // asked (input.h's takePracticeSteps).
        script::addCommand("practice_steps", [](const script::Call &)
                           { return script::Node{static_cast<uint32_t>(takePracticeSteps()), script::kInt}; });
        song_log::install();
        discord_status::install();
        EntryHook<GotoScreenTag>::install(runtime, addresses.uiGotoScreen, onGotoScreen);
        runtime.replaceFunction(addresses.scePadRead, padRead);
        runtime.replaceFunction(addresses.scePadInfoAct, padInfoAct);
    }

    void setScriptedWhammy(float down)
    {
        const float d = std::clamp(down, 0.0f, 1.0f);
        s_scriptedLy.store(d > 0.0f ? static_cast<uint8_t>(std::lround(128.0f * (1.0f - d))) : 255u,
                           std::memory_order_relaxed);
    }

    void setScriptedPad(uint16_t pressed)
    {
        if (timing::on() && (pressed & ~s_scripted.load(std::memory_order_relaxed)))
            s_scriptedAt.store(timing::now(), std::memory_order_relaxed);
        s_scripted.store(pressed, std::memory_order_relaxed);
    }
}
