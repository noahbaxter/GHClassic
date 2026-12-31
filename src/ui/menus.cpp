#include "ui/menus.h"

#include "addresses.h"
#include "build_info.h"
#include "content/locale.h"
#include "disc/ark.h"
#include "dta.h"
#include "guest.h"
#include "hook.h"
#include "instrument_icons.h"
#include "script.h"
#include "ui/typed_name.h"

#include <SDL3/SDL.h>

#include <string>

namespace gh2
{
    namespace
    {
        // {quit_app}: closes the app as closing its window does.
        script::Node quitApp(const script::Call &)
        {
            SDL_Event event{};
            event.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&event);
            return {};
        }

        // GHScreen::OnMsg(ButtonDownMsg): a1 the screen, a2 the message,
        // whose array has the button third and the player fourth. Select is
        // the player's menu (profiles.dta), which decides where it opens. A
        // press that turned to another screen is handled: this screen's own
        // handlers would run with none current, {ui current_screen} 0, which
        // a script calling on it stops the game at.
        constexpr int32_t kPadSelect = 8;
        uint32_t s_uiChanging = 0u;

        struct SelectTag;

        bool onButtonDown(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            const uint32_t nodes = load<uint32_t>(rdram, load<uint32_t>(rdram, args.a[2]));
            if (load<int32_t>(rdram, nodes + 0x10u) != kPadSelect)
                return false;
            const int32_t player = load<int32_t>(rdram, nodes + 0x18u);
            script::run(rdram, ctx, runtime, "{ghc_user_press " + std::to_string(player) + "}");
            args.restore(ctx);
            if (load<uint32_t>(rdram, s_uiChanging) == 0u)
                return false;
            // The DataNode it returns, at $a0: 1, an int.
            store<uint32_t>(rdram, args.a[0], 1u);
            store<uint32_t>(rdram, args.a[0] + 4u, 0u);
            SET_GPR_U32(ctx, 2, args.a[0]);
            leave(ctx);
            return true;
        }

        // {ghc_user_watching <bool>}: whether {ghc_user_watch} runs each
        // poll, a player's menu waiting to come back up (profiles.dta).
        bool s_watching = false;
        script::Node userWatching(const script::Call &call)
        {
            s_watching = call.size() > 1 && call.arg(1).value != 0u;
            return {};
        }

        struct WatchTag;

        void onUiPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!s_watching)
                return;
            const R5900Context saved = *ctx;
            script::run(rdram, ctx, runtime, "{ghc_user_watch}");
            *ctx = saved;
        }
    }

    void installSongMenus()
    {
        // The settings pages last: Gameplay, HUD and Highway take their rows'
        // handlers (GHC_LIST_HANDLERS).
        for (const char *dta : {kAudioSettingsDta, kOptionsMenuDta, kBonusVideosDta, kPauseMenuDta, kResultsScreenDta,
                                kPracticeModeDta, kPauseSettingsDta, kSettingsPagesDta, kGameSettingsDta})
            script::patchUi(dta, true);
    }

    void installMenus(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_uiChanging = addresses.uiChanging;
        Override<SelectTag>::install(runtime, addresses.ghScreenOnButtonDown, onButtonDown);
        EntryHook<WatchTag>::install(runtime, addresses.uiManagerPoll, onUiPoll);
        script::addCommand("quit_app", quitApp);
        script::addCommand("ghc_user_watching", userWatching);
        installTypedName();
        // The main menu's version line (main_menu.dta).
        script::patchUi("{set $ghc_version \"" + build::shownVersion() + "\"}");
        // The menus' rules (config/menus.toml), then what applies them.
        script::patchUi(kMenuRulesDta);
        script::patchUi(kSfxDta);
        script::patchUi(kFretsDta);
        script::patchUi(kPickerDta);
        script::patchUi(kSearchDta);
        script::patchUi(kRowsDta);
        // Before the screens that hold its panel (ui/players.h).
        script::patchUi(kProfilesDta);
        script::patchUi(kFretColorsDta);
        script::patchUi(kMainMenuDta);
        for (const InstrumentIcon &sticker : kInstrumentStickers)
            ark::addFile(std::string("ui/image/gen/ghc_sticker_") + sticker.part + ".png_ps2",
                         std::vector<uint8_t>(sticker.bitmap, sticker.bitmap + sticker.size));
        // The online board's pictures (leaderboards.dta).
        for (const InstrumentIcon &icon : kInstrumentIcons)
            ark::addFile(std::string("ui/image/gen/ghc_icon_") + icon.part + ".png_ps2",
                         std::vector<uint8_t>(icon.bitmap, icon.bitmap + icon.size));
        for (const InstrumentIcon &icon : kBoardIcons)
            ark::addFile(std::string("ui/image/gen/ghc_board_") + icon.part + ".png_ps2",
                         std::vector<uint8_t>(icon.bitmap, icon.bitmap + icon.size));
        script::patchUi(kHighscorePanelDta);
        script::patchUi(kSelCharacterDta);
        script::patchUi(kQuickplayDta);
        script::patchUi(kCampaignsDta);
        // Before the pickers, whose character screen keeps its panel loaded.
        script::patchUi(kPreshowGuitaristDta);
        script::patchUi(kQuickplayPickersDta);
        script::patchUi(kQuickplaySetupDta);
        // After the pickers, whose venue screen Face-Off's maps take.
        script::patchUi(kMultiplayerDta);
        script::patchUi(kInSongDta);
        locale::add("ghc_select_campaign", "select campaign");
        locale::add("campaign_gh1", "GUITAR HERO");
        locale::add("campaign_gh2", "GUITAR HERO II");
        locale::add("campaign_gh2x", "GUITAR HERO 2X");
        locale::add("campaign_gh80s", "ROCKS THE 80S");
        locale::add("ghc_theme", "THEME");
        locale::add("ghc_setlist", "SETLIST");
        locale::add("ghc_sort", "SEARCH/SORT");
        locale::add("ghc_search_close", "CLOSE");
        locale::add("ghc_section", "SECTION");
        locale::add("ghc_map", "MAP");
        locale::add("ghc_hd", "HD");
        locale::add("ghc_sd", "SD");
        // Face-Off's, each player's look in turn (ui/dta/multiplayer.dta).
        locale::add("ghc_hd_hd", "HD / HD");
        locale::add("ghc_hd_sd", "HD / SD");
        locale::add("ghc_sd_hd", "SD / HD");
        locale::add("ghc_sd_sd", "SD / SD");
        locale::add("setlist_gh1", "GH1");
        locale::add("setlist_gh2", "GH2");
        locale::add("setlist_gh2x", "GH2X");
        locale::add("setlist_gh80s", "80s");
        // Placeholders: the note engine (note_engine.h) shown and picked.
        locale::add("ghc_engine_gh1", "ENGINE GH1");
        locale::add("ghc_engine_gh2", "ENGINE GH2");
        // The campaign picker's, whose poster shows which (campaigns.dta).
        locale::add("ghc_engine", "ENGINE");
    }
}
