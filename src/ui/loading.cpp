#include "ui/loading.h"

#include "content/campaigns.h"
#include "guest.h"
#include "host/pad.h"
#include "hook.h"
#include "milo/layout.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "script.h"
#include "settings/settings.h"
#include "ui/screen_loads.h"

#include <string>

namespace gh2::loading
{
    namespace
    {
        // Each screen held while what follows it loads, for a song's poster
        // (loading.dta) the screen it leads to, and the seconds it is up once
        // in, on the clock it animates by (TaskMgr's UI seconds). Those
        // bring the change to it to as long as retail GH2's in PCSX2, from
        // the change to the next screen settled: 8.3 s into a song (Shout at
        // the Devil in Battle), 4.8 s back to the main menu
        // (scenarios/song_loading_authentic.dta). GH1's look has retail
        // GH1's: 9.3 s into I Love Rock and Roll in its arena (8.3 into
        // Cochise in the small club), 3.5 s back. The 80s' are GH2's.
        struct Poster
        {
            const char *screen, *song;
            float hold, gh1Hold;
        };
        constexpr Poster kPosters[] = {{"loading_screen", "game_screen", 4.8f, 6.8f},
                                       {"practice_loading_screen", "practice_game_screen", 4.8f, 6.8f},
                                       {"meta_loading_screen", nullptr, 3.8f, 1.4f}};

        uint32_t s_held = 0u; // the poster up, held from `s_since` on
        float s_since = 0.0f;
        // From a change to a poster until it is let go, each frame: a button
        // pressed lets it go once what follows has loaded. The one that
        // started the song, still held, only once let go and pressed again.
        bool s_watching = false, s_skip = false;
        uint16_t s_down = 0u; // the buttons held as last looked
        const Addresses *s_addresses = nullptr;

        bool on() { return settings::authentic(settings::kSongLoading); }

        std::string nameOf(uint8_t *rdram, uint32_t object)
        {
            const uint32_t text = object != 0u ? load<uint32_t>(rdram, object + milo::object::kName) : 0u;
            return text != 0u ? reinterpret_cast<const char *>(getMemPtr(rdram, text)) : "";
        }
        const Poster *posterNamed(const std::string &name)
        {
            for (const Poster &poster : kPosters)
                if (name == poster.screen)
                    return &poster;
            return nullptr;
        }
        float uiSeconds(uint8_t *rdram)
        {
            return load<float>(rdram, load<uint32_t>(rdram, s_addresses->theTaskMgr + 0x28u) + 0x34u);
        }

        // {ghc_loading <part>}: boot, song_loading or saving, TRUE when it
        // is authentic.
        script::Node part(const script::Call &call)
        {
            const std::string name = call.symbol(1);
            const settings::Key key = name == "boot" ? settings::kBoot
                                      : name == "saving" ? settings::kSaving
                                                         : settings::kSongLoading;
            return script::Node{settings::authentic(key) ? 1u : 0u, script::kInt};
        }

        // {ghc_song_ahead}: with no posters, the parts of a song that are the
        // same on any difficulty (its notes and audio are not) loading behind
        // the screen up, let go once that is left, by when the song's screen
        // has taken them if it is the next. UIManager's: which part of a
        // change it is in, and the screen up.
        constexpr uint32_t kChange = 0x28u, kCurrent = 0x40u;
        uint32_t s_aheadOf = 0u; // the screen up as it began
        bool s_asked = false;
        script::Node songAhead(const script::Call &call)
        {
            if (on())
                return {};
            script::runKept(call.rdram, call.ctx, call.runtime,
                            "{if {! {exists ghc_ahead}} {new GHScreen ghc_ahead (panels world_panel track_panel hud mtv_overlay_panel)}}"
                            "{ghc_preload ghc_ahead}");
            s_asked = true;
            return {};
        }

        // A song left past meta_loading_screen: the bank loader's reset, as
        // that screen's, once the song's screen is gone.
        uint32_t s_resetFrom = 0u;

        struct FrameTag;
        void onFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_watching)
            {
                const uint16_t down = buttonsDown();
                s_skip = s_skip || (down & ~s_down) != 0u;
                s_down = down;
            }
            const uint32_t ui = GPR_U32(ctx, 4);
            if (load<uint32_t>(rdram, ui + kChange) != 0u)
                return;
            const uint32_t current = load<uint32_t>(rdram, ui + kCurrent);
            if (s_resetFrom != 0u && current != s_resetFrom)
            {
                s_resetFrom = 0u;
                const EntryArgs args(ctx);
                script::runKept(rdram, ctx, runtime, "{{game get_bank_loader} reset}");
                args.restore(ctx);
            }
            if (!s_asked && s_aheadOf == 0u)
                return;
            if (s_asked)
            {
                s_asked = false;
                s_aheadOf = current;
                return;
            }
            if (current == s_aheadOf)
                return;
            s_aheadOf = 0u;
            const EntryArgs args(ctx);
            script::runKept(rdram, ctx, runtime, "{ghc_unpreload ghc_ahead}");
            args.restore(ctx);
        }

        struct ExitingTag;
        bool onExiting(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t screen = GPR_U32(ctx, 4);
            const Poster *poster = on() ? posterNamed(nameOf(rdram, screen)) : nullptr;
            if (!poster)
                return false;
            const float now = uiSeconds(rdram);
            if (s_held != screen)
            {
                s_held = screen;
                s_since = now;
            }
            if (s_skip || now - s_since >= (campaigns::look() == "gh1" ? poster->gh1Hold : poster->hold))
            {
                s_watching = false;
                return false;
            }
            SET_GPR_U32(ctx, 2, 1u);
            leave(ctx);
            return true;
        }

        // A change to a song's poster from the menus, which alone have no
        // song of theirs loaded: to its song, with what the poster's panel
        // does as it comes up (loading_panel's enter) done first. And one to
        // meta_loading_screen: where it would go once in (pause.dta's
        // TRANSITION_COMPLETE_MSG), its bank loader reset once the song's
        // screen is left.
        struct GotoTag;
        bool onGoto(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const Poster *poster = posterNamed(nameOf(rdram, GPR_U32(ctx, 5)));
            if (!poster)
                return false;
            s_held = 0u;
            if (on())
            {
                s_watching = true;
                s_skip = false;
                s_down = buttonsDown();
                return false;
            }
            if (!poster->song)
            {
                s_resetFrom = load<uint32_t>(rdram, GPR_U32(ctx, 4) + kCurrent);
                script::runKept(rdram, ctx, runtime,
                                "{if_else {meta_loading_screen get autosave}"
                                " {autosave_goto {meta_loading_screen get next_screen}}"
                                " {do {meta_loading_screen set autosave TRUE} {ui goto_screen {meta_loading_screen get next_screen}}}}");
            }
            else if (screen_loads::menusUp(rdram))
                script::runKept(rdram, ctx, runtime,
                                std::string("{{game get_bank_loader} reset} {meta set won_campaign FALSE} {ui goto_screen ") +
                                    poster->song + "}");
            else
                return false;
            leave(ctx);
            return true;
        }

        struct MetaExitingTag;
        bool onMetaExiting(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (on())
                return false;
            SET_GPR_U32(ctx, 2, 0u);
            leave(ctx);
            return true;
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::addCommand("ghc_loading", part);
        script::addCommand("ghc_song_ahead", songAhead);
        EntryHook<FrameTag>::install(runtime, addresses.uiManagerPoll, onFrame);
        Override<ExitingTag>::install(runtime, addresses.ghScreenExiting, onExiting);
        Override<GotoTag>::install(runtime, addresses.uiGotoScreen, onGoto);
        Override<MetaExitingTag>::install(runtime, addresses.metaPanelExiting, onMetaExiting);
    }
}
