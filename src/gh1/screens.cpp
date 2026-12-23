#include "gh1/screens.h"

namespace gh2::gh1
{
    namespace
    {
        // Where an object of GH2's goes to be out of sight.
        constexpr float kAway = -5000.0f;

        // GH1's portraits and their lit Views, named for its folders, by
        // GH2's characters (gh1/guitarist.h), for scripts to find by them.
        const std::vector<std::pair<const char *, const char *>> kHeroes = {
            {"sc_char_hair_metal", "sc_char_glam"}, {"sc_char_nu_metal", "sc_char_goth"}, {"sc_char_hiphop", "sc_char_funk1"}};
    }

    const std::vector<Screen> &screens()
    {
        static const std::vector<Screen> kScreens = {
            {"main"},
            {"chooseprof"},
            {"nameprof"},
            {"sel_diff_career"},
            {"sel_difficulty"},
            {"career"},
            // GH2's venue buttons are named for its venues, here those
            // standing in for GH1's (gh1/songs.h), and its map takes its
            // frame by a group of its anims.
            {.gh1 = "sel_venue",
             .renamed = {{"sv_basement.btn", "sv_battle.btn"},
                         {"sv_small_club.btn", "sv_small1.btn"},
                         {"sv_big_club.btn", "sv_big.btn"}},
             .without = {"sv_small2.btn", "sv_stone.btn"},
             .frames = {{"venue_anims.grp", "sv_map.view"}}},
            // GH1 has one setlist for career and quickplay.
            {"sel_song"},
            {"sel_song", "sel_song_quickplay"},
            // GH2's options are six: GH1's game settings are its audio
            // settings and GH1's data settings its memory card, and its
            // video settings and band screens have rows in their look, and
            // the port's own game settings a row after them (ui/dta/
            // game_settings.dta), the name GH1 has for its audio, which
            // goes by GH2's: seven rows in the room of GH1's four.
            {.gh1 = "options",
             .renamed = {{"op_game.btn", "op_audio.btn"}, {"op_data.btn", "memory_card.btn"}},
             .rows = {{"op_audio.btn", 12.0f, nullptr, "Audio Settings"},
                      {"video_settings.btn", -14.0f, "op_audio.btn", "op_video_settings"},
                      {"game_settings.btn", -40.0f, "op_audio.btn", "Game Settings"},
                      {"op_data.btn", -66.0f, "memory_card.btn", "op_data_settings"},
                      {"memory_card.btn", -92.0f},
                      {"op_bonus.btn", -118.0f},
                      {"op_credit.btn", -144.0f}}},
            {"tutorials"},
            {"bonus_material"},
            {"loading"},
            {"meta_loading"},
            // GH1's results take any button to go on; GH2's buttons for
            // going on and for its breakdown by section (endgame.dta's
            // me_morestats.btn) show in GH2's look, beside GH1's paper.
            {.gh1 = "endgame",
             .with = {"me_continue.btn", "me_morestats.btn", "newspaper_buttons.mesh", "newspaper_buttons.mat",
                      "newspaper_buttons.tex", "me_maskingtape1.mesh", "me_maskingtape2.mesh", "me_maskingtape3.mesh",
                      "me_maskingtape4.mesh", "me_maskingtape1.mat", "me_maskingtape2.mat", "me_maskingtape1.tex"},
             .placed = {{"newspaper_buttons.mesh", 198.0f, 5.0f, -75.0f},
                        {"me_continue.btn", 198.0f, 0.0f, -63.0f},
                        {"me_morestats.btn", 198.0f, 0.0f, -88.0f},
                        {"me_maskingtape1.mesh", kAway, 0.0f, 0.0f},
                        {"me_maskingtape2.mesh", 183.0f, 4.0f, -37.0f, 0.75f},
                        {"me_maskingtape3.mesh", kAway, 0.0f, 0.0f},
                        {"me_maskingtape4.mesh", kAway, 0.0f, 0.0f}}},
            {"cashaward"},
            {"complete"},
            {"highscore"},
            {"splash"},
            {"guitar_help"},
            {"dialog"},
            // GH1 picks a hero from a wall of portraits, each lit by its own
            // View, for the script to light (ui/dta/sel_character.dta).
            // GH2's list still does the picking, out of sight, and its
            // placer stands the hero where GH1's own scene for one does
            // (char_single.gh).
            {.gh1 = "sel_character",
             .renamed = kHeroes,
             .placed = {{"char_single.placer", -10.0f, -640.0f, -48.0f}, {"character.lst", kAway, 0.0f, 0.0f}}},
            // GH2's guitar is its display's, shown by a proxy, here in GH1's
            // case.
            {.gh1 = "sel_guitar", .without = {"guitar.grp"}, .placed = {{"guitar.pxy", 15.0f, -685.0f, -10.0f, 0.8f}}},
            // GH2's guitar and character stand in GH1's shop window. The
            // guitar is where GH1's is through its own camera for it
            // (guitar_display.gh's guitar_store.view, 1.6 times its size at
            // (-33 0 -30), from guitar_setup.cam at (6.58 -216 0)): as much
            // larger as the store's camera is further, then fitted to a
            // capture, GH2's guitar not sitting on its proxy as GH1's does
            // on its placer. GH2 turns it the same way at the same rate
            // (guitar_single.tnm) but upright, where the keys of GH1's
            // guitar_store.tnm lean it back 14 degrees. The character's
            // group is moved by the script (menus.dta) and drawn first,
            // behind the glass and the shop's front as GH1's is. Its song
            // logos, which GH1 has none of, are out of sight.
            {.gh1 = "store",
             .without = {"us_gate.tnm", "us_gate.trans", "UITrigger.trg"},
             .with = {"char_placer.grp"},
             .placed = {{"guitar.grp", -156.7f, 477.1f, 10.0f, 5.61f},
                        {"song_logos.pic", kAway, 0.0f, 0.0f},
                        {"st_sold.mesh", kAway, 0.0f, 0.0f}},
             .tilted = {{"guitar_single.tnm", 14.0f}},
             .turned = {{"guitar_single.tnm", 180.0f}},
             .first = {"char_placer.grp"}},
            // The street's walls run on behind the room in the window, which
            // hides them by its depth in GH1: here they are painted first.
            {.gh1 = "store_back", .first = {"us_wall1.mesh", "us_wall2.mesh"}},
            // GH1 has a tape for a video and a CD for a song, each a scene
            // of its own through the same camera: both are GH2's panel for
            // the tape here, for the script to show one of and stand where
            // GH1's camera for them saw it (menus.dta).
            {.gh1 = "store_video", .also = "store_cd"},
            {"store_bought"},
            // GH1 marks a new status with a newspaper, where GH2 has a
            // sponsor's letter for the status reached (endgame.dta's
            // status_panel).
            {"status_1", "sponsorship1"},
            {"status_2", "sponsorship2"},
            {"status_3", "sponsorship3"},
            {"status_4", "sponsorship4"},
            {"status_5", "sponsorship5"},
            {"status_6", "sponsorship6"},
            {"status_7", "sponsorship7"},
            // GH1's pause has one row for its settings, as the port's has
            // (ui/dta/game_settings.dta): its own four.
            {.gh1 = "pause",
             .renamed = {{"pause_resume.btn", "resume.btn"},
                         {"pause_restart.btn", "restart.btn"},
                         {"pause_options.btn", "audio_options.btn"},
                         {"pause_quit.btn", "quit.btn"}}},
            {.gh1 = "pause_controller", .renamed = {{"pause_controller_resume.btn", "resume.btn"}}},
            // GH1's settings in a song are GH2's audio settings there, its
            // tick box GH2's by its row. The same frame again is GH2's video
            // settings there, which GH1 has none of: its one row GH1's
            // stereo row by that name, at the top (ui/dta/game_settings.dta
            // puts the sliders away).
            {.gh1 = "pause_settings", .gh2 = "pause_audio_settings", .placed = {{"stereo.chk", -72.0f, -15.0f, -116.0f}}},
            {.gh1 = "pause_settings",
             .gh2 = "pause_video_settings",
             .renamed = {{"gs_stereo.btn", "widescreen.btn"}},
             .rows = {{"widescreen.btn", -10.0f, nullptr, "WIDESCREEN DISPLAY"}},
             .placed = {{"widescreen.chk", -75.0f, -15.0f, -14.0f}}},
            {.gh1 = "tut_pause",
             .renamed = {{"tut_pause_resume.btn", "resume.btn"},
                         {"tut_pause_restart.btn", "restart.btn"},
                         {"tut_pause_quit.btn", "quit.btn"}}},
            {"tut_pause_controller"},
            // GH1 has one list of buttons where GH2 has one for a career
            // and one for the rest: its own is GH2's for the rest, with the
            // career's Practice in it, shown where GH2's is (ui/dta/
            // game_settings.dta), and the career's goes. Its View is 2.2
            // times as tall: four rows 31 apart where GH1's three are 33,
            // from under the difficulty down to the frame.
            {.gh1 = "lose",
             .renamed = {{"lose_buttons.view", "normal_buttons.view"},
                         {"lose_restart.btn", "lose_restart_normal.btn"},
                         {"lose_selsong.btn", "lose_selsong_normal.btn"},
                         {"lose_quit.btn", "lose_quit_normal.btn"}},
             .without = {"career_buttons.view", "lose_restart_career.btn", "lose_selsong_career.btn",
                         "lose_quit_career.btn"},
             .rows = {{"lose_restart_normal.btn", -75.0f},
                      {"lose_practice_career.btn", -89.0f, "lose_selsong_normal.btn", "PRACTICE"},
                      {"lose_selsong_normal.btn", -103.0f},
                      {"lose_quit_normal.btn", -117.0f}}},
            // GH1 has one screen for beating medium, hard and expert,
            // where GH2 has a letter for each (endgame.dta's
            // win_game_panel).
            {"win_game", "win_medium"},
            {"win_game", "win_hard"},
            {"win_game", "win_expert"},
            {"win_easy"},
            // GH1's game settings are GH2's audio settings, its tick box
            // GH2's where GH1's own stands. GH1's rows for playing left
            // handed are GH2's video settings' (menus.dta hides them).
            {.gh1 = "game_settings", .placed = {{"stereo.chk", -35.2f, -15.0f, -53.7f}}},
            // GH1's data settings are GH2's memory card screen: autosave,
            // save and load. The rest of GH1's rows are GH2's band screen's.
            {.gh1 = "data_settings",
             .gh2 = "mem_card",
             .renamed = {{"ds_autosave.btn", "autosave.btn"},
                         {"ds_saveprof.btn", "save_bands.btn"},
                         {"ds_loadprof.btn", "load_bands.btn"},
                         {"ds_title.lbl", "title.lbl"},
                         {"ds_title2.lbl", "title2.lbl"}},
             .rows = {{"autosave.btn", 30.0f}, {"save_bands.btn", 5.0f}, {"load_bands.btn", -20.0f}},
             .placed = {{"autosave.chk", -94.0f, -10.5f, 2.0f}}},
            // GH2's screen for one band, to rename or delete it, on GH1's
            // poster for deleting one: its title the band's name, its first
            // two rows those (menus.dta hides the rest).
            {.gh1 = "delprof",
             .gh2 = "manage_band",
             .renamed = {{"cp_band0.btn", "rename_band.btn"},
                         {"cp_band1.btn", "delete_band.btn"},
                         {"dp_title.lbl", "manage_band.lbl"}},
             .rows = {{"rename_band.btn", 75.0f}, {"delete_band.btn", 40.0f}}},
            // As its hero screen for one: each player's lit portrait a View
            // for the script to light (menus.dta), and GH2's placers either
            // side of the wall.
            {.gh1 = "multi_sel_character",
             .renamed = kHeroes,
             .placed = {{"char_multi0.placer", -43.0f, -650.0f, -48.0f}, {"char_multi1.placer", 32.0f, -650.0f, -48.0f}}},
            {"multi_sel_guitar"},
            {"multi_compete"},
        };
        return kScreens;
    }
}
