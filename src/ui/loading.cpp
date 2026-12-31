#include "ui/loading.h"

#include "content/campaigns.h"
#include "guest.h"
#include "host/pad.h"
#include "hook.h"
#include "milo/layout.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "render/frame.h"
#include "render/mesh_capture.h"
#include "render/native_mat.h"
#include "script.h"
#include "settings/settings.h"
#include "ui/screen_loads.h"

#include <chrono>
#include <memory>
#include <set>
#include <string>
#include <vector>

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

        // A song's screen: the panels of it that are the same on any
        // difficulty (its notes and audio are not), which can load ahead
        // behind the menus, and the screen they load ahead as.
        struct SongScreen
        {
            const char *screen, *ahead;
            std::vector<std::string> panels;
        };
        const SongScreen kSongScreens[] = {
            {"game_screen", "ghc_ahead", {"world_panel", "track_panel", "hud", "mtv_overlay_panel"}},
            {"practice_game_screen", "ghc_practice_ahead", {"practice_panel", "track_panel", "hud", "mtv_overlay_panel"}}};
        const SongScreen *songScreenNamed(const std::string &name)
        {
            for (const SongScreen &song : kSongScreens)
                if (name == song.screen)
                    return &song;
            return nullptr;
        }

        // {ghc_song_ahead [screen]}: with no posters, those of that song
        // screen's (game_screen's if none) loading behind the screen up, let
        // go once that is left, by when the song's screen has taken them if
        // it is the next. UIManager's: which part of a change it is in, and
        // the screen up.
        constexpr uint32_t kChange = 0x28u, kCurrent = 0x40u;
        uint32_t s_aheadOf = 0u; // the screen up as it began
        const SongScreen *s_ahead = nullptr;
        bool s_asked = false;
        script::Node songAhead(const script::Call &call)
        {
            const SongScreen *song = songScreenNamed(call.size() > 1 ? call.symbol(1) : "game_screen");
            if (on() || !song || (s_ahead && s_ahead != song))
                return {};
            std::string panels;
            for (const std::string &panel : song->panels)
                panels += " " + panel;
            s_ahead = song;
            script::runKept(call.rdram, call.ctx, call.runtime,
                            std::string("{if {! {exists ") + song->ahead + "}} {new GHScreen " + song->ahead +
                                " (panels" + panels + ")}} {ghc_preload " + song->ahead + "}");
            s_asked = true;
            return {};
        }

        // CharClipFilter::Load has its clip set delete the clips its song has
        // no use for (filter_clips, char_objects.dta): the other tempo's, and
        // of win and win_finals the one a win of it will not play. A set
        // loading ahead behind a career's song list has no song yet, only the
        // one the list came up on, and a win whose group was emptied for that
        // one's plays no clip at all, which stops the game. So the sets
        // loaded ahead are asked once their song's screen has loaded.
        std::vector<uint32_t> s_unfiltered; // their Hmx::Objects
        struct FilterTag;
        bool onClipFilterLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!s_ahead)
                return false;
            const uint32_t object = load<uint32_t>(rdram, GPR_U32(ctx, 4));
            runtime->callGuestFunction(rdram, ctx, s_addresses->objectLoad, {object, GPR_U32(ctx, 5)});
            if (const uint32_t set = load<uint32_t>(rdram, object + milo::object::kDir))
                s_unfiltered.push_back(load<uint32_t>(rdram, set));
            leave(ctx);
            return true;
        }
        // {ghc_unfiltered}: the next of them, taken off the list.
        script::Node unfiltered(const script::Call &)
        {
            const uint32_t set = s_unfiltered.back();
            s_unfiltered.pop_back();
            return {set, script::kObject};
        }
        void filterClips(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            while (!s_unfiltered.empty())
                script::runKept(rdram, ctx, runtime, "{handle ({ghc_unfiltered} filter_clips)}");
        }

        // What a song will draw, for the renderer to upload before it does
        // (render/frame.h, ahead): every mesh under its panels' directories,
        // each with its material's passes, taken once they have loaded. A
        // directory is walked once: it lists itself among its own. Behind
        // the menus as its parts load ahead, and as its screen is changed
        // to, the rest: that change waits until all of it is up.
        std::vector<uint32_t> s_warmMeshes;
        std::set<uint32_t> s_warmDirs;
        std::set<std::string> s_walked; // the panels walked
        constexpr const char *kWarm =
            "{func ghc_warm_dir ($dir)"
            " {if $dir {do {$dir iterate Mesh $m {ghc_warm_mesh $m}}"
            " {$dir iterate ObjectDir $d {if {ghc_warm_new $d} {ghc_warm_dir $d}}}}}}";
        // The mesh, from the Hmx::Object script has: the whole object it is
        // part of, as a cast finds it (PsMesh::Copy, 0x19dc78).
        script::Node warmMesh(const script::Call &call)
        {
            const uint32_t object = call.object(1);
            if (object != 0u)
                s_warmMeshes.push_back(object +
                                       static_cast<int32_t>(load<int16_t>(call.rdram, load<uint32_t>(call.rdram, object))));
            return {};
        }
        script::Node warmNew(const script::Call &call)
        {
            return {s_warmDirs.insert(call.object(1)).second ? 1u : 0u, script::kInt};
        }
        script::Node warmDone(const script::Call &call)
        {
            auto draws = ahead() ? std::make_shared<std::vector<DrawCall>>(*ahead())
                                 : std::make_shared<std::vector<DrawCall>>();
            for (const uint32_t mesh : s_warmMeshes)
            {
                std::shared_ptr<const MeshData> geometry =
                    capturedMesh(call.rdram, load<uint32_t>(call.rdram, mesh + milo::mesh::kOwner));
                if (!geometry || geometry->verts.empty() || geometry->indices.empty())
                    continue;
                uint32_t mat = load<uint32_t>(call.rdram, mesh + milo::mesh::kMat);
                if (mat == 0u)
                    mat = load<uint32_t>(call.rdram, s_addresses->defaultMat);
                for (; mat != 0u; mat = nextPass(call.rdram, mat))
                {
                    DrawCall &draw = draws->emplace_back();
                    draw.mesh = geometry;
                    draw.material = readMaterial(call.rdram, mat);
                }
            }
            ahead() = std::move(draws);
            s_warmMeshes.clear();
            s_warmDirs.clear();
            return {};
        }

        // Those of `panels` not walked yet added to what is uploaded ahead.
        void walk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const std::vector<std::string> &panels)
        {
            std::string text;
            for (const std::string &panel : panels)
                if (s_walked.insert(panel).second)
                    text += "{ghc_warm_dir {" + panel + " loaded_dir}}";
            if (!text.empty())
                script::runKept(rdram, ctx, runtime, text + "{ghc_warm_done}");
        }
        // {ghc_walk_ahead}: the song's parts loaded ahead, once they have.
        script::Node walkAhead(const script::Call &call)
        {
            if (s_ahead)
                walk(call.rdram, call.ctx, call.runtime, s_ahead->panels);
            return {};
        }
        void letGo()
        {
            ahead().reset();
            s_walked.clear();
        }

        // UIScreen::ArePanelsLoaded for a song's screen: not until what it
        // draws is on the GPU too, its panels all walked, or kGateFor after
        // they loaded for a renderer that never says so.
        constexpr auto kGateFor = std::chrono::seconds(3);
        PS2Runtime::RecompiledFunction s_arePanelsLoaded = nullptr;
        uint32_t s_gated = 0u; // the song screen waited on
        std::chrono::steady_clock::time_point s_gatedSince;
        struct LoadedTag;
        bool onArePanelsLoaded(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t screen = GPR_U32(ctx, 4);
            const SongScreen *song = songScreenNamed(nameOf(rdram, screen));
            if (!song)
                return false;
            const EntryArgs args(ctx);
            bool ready = runtime->callGuestFunction(rdram, ctx, s_addresses->uiScreenArePanelsLoaded, {screen},
                                                    s_arePanelsLoaded) != 0u;
            if (ready)
            {
                const auto now = std::chrono::steady_clock::now();
                if (s_gated != screen)
                {
                    s_gated = screen;
                    s_gatedSince = now;
                    std::vector<std::string> panels = song->panels;
                    panels.push_back("game");
                    walk(rdram, ctx, runtime, panels);
                }
                ready = !ahead() || aheadLeft(ahead().get()) == 0u || now - s_gatedSince >= kGateFor;
                if (ready)
                    filterClips(rdram, ctx, runtime);
            }
            args.restore(ctx);
            SET_GPR_U32(ctx, 2, ready ? 1u : 0u);
            leave(ctx);
            return true;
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
            // A song's screen up draws all it was waited on for itself.
            const bool song = songScreenNamed(nameOf(rdram, current)) != nullptr;
            if (song && s_gated != 0u)
            {
                s_gated = 0u;
                letGo();
            }
            // One cut off by another change waits afresh the next time.
            else if (!song)
                s_gated = 0u;
            if (s_asked)
            {
                s_asked = false;
                s_aheadOf = current;
                return;
            }
            if (s_aheadOf == 0u)
                return;
            const EntryArgs args(ctx);
            if (current == s_aheadOf)
            {
                if (s_walked.empty())
                    script::runKept(rdram, ctx, runtime, std::string("{if {ghc_preloaded ") + s_ahead->ahead +
                                                             "} {ghc_walk_ahead}}");
                args.restore(ctx);
                return;
            }
            if (!song)
                letGo();
            script::runKept(rdram, ctx, runtime, std::string("{ghc_unpreload ") + s_ahead->ahead + "}");
            s_aheadOf = 0u;
            s_ahead = nullptr;
            s_unfiltered.clear();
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
        script::addCommand("ghc_unfiltered", unfiltered);
        script::addCommand("ghc_warm_mesh", warmMesh);
        script::addCommand("ghc_warm_new", warmNew);
        script::addCommand("ghc_warm_done", warmDone);
        script::addCommand("ghc_walk_ahead", walkAhead);
        script::runWhenUiReady(kWarm);
        s_arePanelsLoaded = runtime.lookupFunction(addresses.uiScreenArePanelsLoaded);
        Override<LoadedTag>::install(runtime, addresses.uiScreenArePanelsLoaded, onArePanelsLoaded);
        Override<FilterTag>::install(runtime, addresses.charClipFilterLoad, onClipFilterLoad);
        EntryHook<FrameTag>::install(runtime, addresses.uiManagerPoll, onFrame);
        Override<ExitingTag>::install(runtime, addresses.ghScreenExiting, onExiting);
        Override<GotoTag>::install(runtime, addresses.uiGotoScreen, onGoto);
        Override<MetaExitingTag>::install(runtime, addresses.metaPanelExiting, onMetaExiting);
    }
}
