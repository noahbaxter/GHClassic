#include "ui/run_overlay.h"

#include "content/locale.h"
#include "dev/run_log.h"
#include "disc/ark.h"
#include "dta.h"
#include "formats/bitmap.h"
#include "guest.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "host/bindings.h"
#include "milo/milo.h"
#include "milo/objects.h"
#include "online/board_client.h"
#include "render/font_bake.h"
#include "save/profiles.h"
#include "script.h"
#include "settings/settings.h"
#include "ui/hud_messages.h"
#include "ui/leaderboards.h"

#include "ps2_runtime_macros.h"
#include "runtime/host_clock.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gh2::run_overlay
{
    namespace
    {
        using TimePoint = ps2x::host_clock::Clock::time_point;
        using Seconds = std::chrono::duration<float>;

        // Frets, then strum up and down.
        constexpr std::array<input::Action, 7> kInputs = {input::kGreen, input::kRed,     input::kYellow, input::kBlue,
                                                          input::kOrange, input::kStrumUp, input::kStrumDown};
        // The ladder's rows (run_overlay_row): #1's, six more for whoever
        // is near you, your saved best's when pinned, and yours, drawn over
        // theirs as you pass them.
        constexpr int kTop = 0, kNear = 6, kPin = 7, kYours = 8;
        // The most rows showing at once.
        constexpr float kRows = 5.0f;
        // In the score meter's space (run_overlay.dta), z up: the meter's top
        // edge, a row and the gap under it, the room over the top row, the
        // room between the bottom row and the meter, and the divider's room.
        constexpr float kFoot = 70.0f, kRowTall = 56.0f, kRowGap = 5.0f, kPad = 9.0f, kBase = 14.0f,
                        kDivider = 20.0f;
        constexpr float kPitch = kRowTall + kRowGap;
        // Opening, seconds: from kRowsFrom each row up out of the meter in
        // kRowUp, the next kRowApart behind, the top first.
        constexpr float kRowsFrom = 0.2f, kRowUp = 0.3f, kRowApart = 0.035f;
        // The top 5 held at least this long, then scrolled down to you,
        // done this long before the first note.
        constexpr float kIntroHold = 2.0f, kScrollBeforeNote = 0.5f;
        // The scroll: this many places a second, at least kScrollMin and at
        // most kScrollMax, minimal's shrink (kShrink) in that.
        constexpr float kPlacesPerSec = 15.0f, kScrollMin = 0.8f, kScrollMax = 2.0f, kShrink = 0.5f;
        // It opens this long before the first note, by when the meters have
        // flown in: room for the opening, the hold and the scroll.
        constexpr float kOpenBeforeNote = 5.2f;
        // How fast your row closes on your place: most of the way in 0.2s.
        constexpr float kClimb = 12.0f;
        // A pass's flash, minimal: back to purple in this long.
        constexpr float kFlash = 0.35f;

        bool s_signedIn = false, s_made = false, s_void = false;
        std::string s_voidWhy; // voidRun's, while s_void
        int s_forcePlace = -1; // a scenario's place for you, -1 your score's
        bool s_meters = true; // the HUD's meters showing (HudPanel::SetMetersShowing)
        std::vector<leaderboards::Run> s_board;   // the passed runs, best first
        bool s_boardComing = false;               // still being read from the service
        float s_you = 0.0f;                       // your place among them as drawn
        float s_pin = 0.0f;                       // how far your saved best is in the top row
        TimePoint s_shownFrom{}, s_frameAt{}, s_scrollFrom{};
        bool s_scrolling = false, s_opened = false;
        float s_flash = 0.0f; // how much of a pass's flash is left, minimal
        int s_flashPlace = 0; // your place at the last frame
        // What the script was last given, to run it again only on a change.
        struct Shown
        {
            std::string text; // run_overlay_row's
            float z, alpha;   // run_overlay_move's
            bool on;
        };
        std::array<Shown, kYours + 1> s_rows{};
        std::string s_dividerShown, s_flashShown;
        const Addresses *s_addresses = nullptr;
        // Player 1's notes this song, from the first's hit window to the
        // last's sustain and window, and the song's time at its last poll,
        // all in ms: a pause between them voids the run.
        std::atomic<float> s_notesFrom{0.0f}, s_notesTo{-1.0f}, s_now{0.0f};
        // Player 1's gems this song, and when the last's hit window closes.
        std::atomic<int> s_gems{0};
        std::atomic<float> s_lastJudged{-1.0f};
        bool s_newBestShown = false, s_fullComboAsked = false;
        // Port 0's buttons down now, at the read before, and each input's presses.
        std::atomic<uint16_t> s_held{0u};
        uint16_t s_last = 0u;
        std::array<std::atomic<uint32_t>, 7> s_counts{};
        std::array<uint32_t, 7> s_shownCounts{};
        uint16_t s_shownHeld = 0xffffu;

        // {run_overlay wanted}                  whether this player gets it
        // {run_overlay board <song> <difficulty> <its parts, words> <the one played>}
        // {run_overlay made}                    the HUD has its rows
        // For scenarios:
        // {run_overlay on}                      as if signed in
        // {run_overlay force_place <place>}
        // {run_overlay void <why>}
        // {run_overlay place|size|voided|notes_over}
        // {run_overlay count <input>}
        script::Node command(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            if (op == "board")
            {
                s_board = leaderboards::passed(call.text(2), call.symbol(3), call.text(4), call.text(5));
                s_boardComing = leaderboards::reading();
            }
            else if (op == "force_place")
                s_forcePlace = static_cast<int>(call.number(2));
            else if (op == "void")
                s_void = true, s_voidWhy = call.text(2);
            else if (op == "on")
                s_signedIn = true;
            else if (op == "made")
                s_made = true;
            else if (op == "place")
                return {static_cast<uint32_t>(std::lround(s_you)), script::kInt};
            else if (op == "size")
                return {static_cast<uint32_t>(s_board.size()), script::kInt};
            else if (op == "voided")
                return {s_void ? 1u : 0u, script::kInt};
            else if (op == "notes_over")
                return {s_notesTo >= 0.0f && s_now > s_notesTo ? 1u : 0u, script::kInt};
            else if (op == "wanted")
                return {(s_signedIn || board_client::signedIn(save::seatProfile(0))) && !run_log::replaying() ? 1u : 0u,
                        script::kInt};
            else if (op == "count")
                return {s_counts[std::min<size_t>(static_cast<size_t>(call.number(2)), 6u)].load(), script::kInt};
            return {};
        }

        // Your saved best on the board, its end for none.
        auto savedBest()
        {
            return std::find_if(s_board.begin(), s_board.end(), [](const auto &entry) { return entry.mine; });
        }

        float secondsToNotes()
        {
            return (s_notesFrom - s_now) / 1000.0f;
        }

        // Fast, then slowing to a stop, as the streak counter's drawer slides
        // (streak/counter_motion.cpp).
        float easeOut(float f)
        {
            const float in = 1.0f - std::clamp(f, 0.0f, 1.0f);
            return 1.0f - in * in * in;
        }

        // Slow at both ends.
        float easeBoth(float f)
        {
            f = std::clamp(f, 0.0f, 1.0f);
            return f * f * (3.0f - 2.0f * f);
        }

        // A score in full up to 999999, a million and up to three figures and an M.
        std::string ladderScore(uint32_t score)
        {
            if (score < 1000000u)
                return std::to_string(score);
            const float millions = static_cast<float>(score) / 1e6f;
            char text[16];
            std::snprintf(text, sizeof text, millions < 10.0f ? "%.2fM" : millions < 100.0f ? "%.1fM" : "%.0fM",
                          millions);
            return text;
        }

        // run_overlay_row's arguments: the name in capitals, and last its text
        // size, `biggest` or smaller past 11 characters so it ends before the rank.
        std::string rowText(std::string name, const std::string &score, int rank, int kind, int medal, float biggest = 13.0f)
        {
            std::transform(name.begin(), name.end(), name.begin(), ::toupper);
            char size[16];
            std::snprintf(size, sizeof size, "%.1f",
                          std::min(biggest, biggest * 11.0f / static_cast<float>(std::max<size_t>(1u, name.size()))));
            return "\"" + name + "\" \"" + score + "\" " + std::to_string(rank) + " " + std::to_string(kind) + " " +
                   std::to_string(medal) + " " + size;
        }

        struct Row
        {
            float y;          // its top, down from the ladder's top
            int i;            // which of the ladder's rows draws it
            std::string text; // rowText's
            float alpha;
            bool fullCombo;
        };

        void setShowing(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, size_t i, bool on)
        {
            Shown &shown = s_rows[i];
            if (on == shown.on)
                return;
            shown.on = on;
            shown.z = -1e6f;
            script::run(rdram, ctx, runtime, "{run_overlay_show " + std::to_string(i) + (on ? " TRUE}" : " FALSE}"));
        }

        // `r` drawn with its middle at `z`.
        void draw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const Row &r, float z)
        {
            setShowing(rdram, ctx, runtime, static_cast<size_t>(r.i), true);
            Shown &shown = s_rows[static_cast<size_t>(r.i)];
            const std::string at = std::to_string(r.i) + " ";
            if (r.text != shown.text)
            {
                shown.text = r.text;
                shown.z = -1e6f; // a void run's name is put elsewhere
                script::run(rdram, ctx, runtime, "{run_overlay_row " + at + r.text + "}");
            }
            if (std::abs(z - shown.z) > 0.05f || std::abs(r.alpha - shown.alpha) > 0.01f)
            {
                shown.z = z;
                shown.alpha = r.alpha;
                script::run(rdram, ctx, runtime,
                            "{run_overlay_move " + at + std::to_string(z) + " " + std::to_string(r.alpha) +
                                (r.fullCombo ? " TRUE}" : " FALSE}"));
            }
        }

        void runIfChanged(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, std::string &shown, const char *call)
        {
            if (call == shown)
                return;
            shown = call;
            script::run(rdram, ctx, runtime, call);
        }

        // The board, if it came after the song was picked: any time up to the
        // ladder's scroll.
        void takeBoard()
        {
            if (!s_boardComing || s_scrolling || leaderboards::reading())
                return;
            s_boardComing = false;
            s_board = leaderboards::passed();
            s_you = static_cast<float>(s_board.size());
        }

        // Whether the ladder is up: not until a little before the first note.
        bool open(TimePoint now)
        {
            if (s_opened)
                return true;
            if (s_notesTo < 0.0f || secondsToNotes() > kOpenBeforeNote)
                return false;
            s_opened = true;
            s_shownFrom = now;
            return true;
        }

        // The scroll from the top 5 down to you, how far along each part is:
        // the minimal ladder first shrinks to one row.
        struct Scroll
        {
            float shrink, down;
            bool done;
        };
        Scroll scroll(TimePoint now, bool minimal, float allRows)
        {
            const float places = minimal ? s_you : std::max(0.0f, s_you - (allRows - 1.0f));
            const float shrinkSecs = minimal && allRows > 1.0f ? kShrink : 0.0f;
            const float downSecs = std::clamp(places / kPlacesPerSec, kScrollMin, kScrollMax - shrinkSecs);
            if (!s_scrolling && Seconds(now - s_shownFrom).count() >= kIntroHold && s_notesTo >= 0.0f &&
                secondsToNotes() <= shrinkSecs + downSecs + kScrollBeforeNote)
            {
                s_scrolling = true;
                s_scrollFrom = now;
            }
            const float t = s_scrolling ? Seconds(now - s_scrollFrom).count() : 0.0f;
            return {!minimal ? 0.0f : shrinkSecs > 0.0f ? easeBoth(t / shrinkSecs) : 1.0f,
                    s_scrolling ? easeBoth((t - shrinkSecs) / downSecs) : 0.0f, t >= shrinkSecs + downSecs};
        }

        // Each frame: the board's runs round your place, you sliding past
        // whoever you overtake.
        void ladder(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t score)
        {
            const auto now = ps2x::host_clock::now();
            const float dt = std::clamp(Seconds(now - s_frameAt).count(), 0.0f, 0.1f);
            s_frameAt = now;
            if (!open(now))
                return;
            // Your place: below every run you haven't beaten. A tie is no
            // pass: the run there first keeps the place, as on the board.
            const int place = s_forcePlace >= 0
                                  ? std::min(s_forcePlace, static_cast<int>(s_board.size()))
                                  : static_cast<int>(std::count_if(s_board.begin(), s_board.end(),
                                                                   [score](const auto &entry) { return entry.score >= score; }));
            const float close = 1.0f - std::exp(-dt * kClimb);
            s_you += (static_cast<float>(place) - s_you) * close;
            if (std::abs(static_cast<float>(place) - s_you) < 0.01f)
                s_you = static_cast<float>(place);

            const bool minimal = settings::get(settings::kLadder) == settings::kLadderMinimal;
            const float allRows = std::min(kRows, static_cast<float>(s_board.size()) + 1.0f);
            const Scroll scrolled = scroll(now, minimal, allRows);
            // Minimal and down to you, your row is alone.
            const bool alone = minimal && scrolled.done;
            const float shownRows = allRows + (1.0f + (minimal ? s_pin : 0.0f) - allRows) * scrolled.shrink;
            // How many of the board's runs are scrolled past.
            const float top = std::max(0.0f, s_you - (shownRows - 1.0f)) * scrolled.down;

            // With ladder_pin_best on, your saved best in the top row over a
            // divider, while you haven't passed it and it is above the runs
            // that show anyway (minimal, once you're alone).
            const size_t best = static_cast<size_t>(savedBest() - s_board.begin());
            const bool pinned = settings::get(settings::kLadderPinBest) != 0 && best < s_board.size() &&
                                static_cast<int>(best) < place &&
                                (minimal ? alone : static_cast<float>(best) + 1.0f <= top);
            s_pin += ((pinned ? 1.0f : 0.0f) - s_pin) * close;
            // The divider's way in: whole once a place is hidden under it.
            const float divider = std::min(top, 1.0f) * s_pin;

            // Slots count down from the ladder's top, the divider's in them.
            const float last = shownRows - 1.0f + divider;
            const auto down = [divider](float slot)
            {
                return slot <= 1.0f ? kPad + slot * kPitch
                                    : kPad + kPitch + divider * kDivider + (slot - 1.0f - divider) * kPitch;
            };
            // Where a run fades off the top: under the divider, or with
            // nothing pinned, over the top row's slot.
            const float fadeFrom = divider + 1.5f * s_pin - 1.0f, fadeOver = 1.0f - 0.5f * s_pin;

            std::vector<Row> rows;
            const auto add = [&](size_t k, int i, float slot, float alpha)
            {
                const auto &entry = s_board[k];
                const int rank = static_cast<int>(k) + (static_cast<int>(k) < place ? 1 : 2);
                rows.push_back({down(slot), i,
                                rowText(leaderboards::shortName(entry.mine ? leaderboards::youName() : entry.name), ladderScore(entry.score),
                                        rank, entry.mine ? 1 : 0, rank <= 3 ? rank : 0),
                                alpha, entry.fullCombo});
            };
            for (size_t k = 0u; !s_void && !alone && k < s_board.size(); ++k)
            {
                // One below you is a slot further down, eased as you pass.
                const float at = static_cast<float>(k);
                const float slot = at + std::clamp(at + 1.0f - s_you, 0.0f, 1.0f) + divider - top;
                const float alpha = std::min(std::clamp(last + 1.0f - slot, 0.0f, 1.0f),
                                             std::clamp((slot - fadeFrom) / fadeOver, 0.0f, 1.0f));
                if (alpha > 0.02f)
                    add(k, k == 0u ? kTop : 1 + static_cast<int>((k - 1u) % static_cast<size_t>(kNear)), slot, alpha);
            }
            if (!s_void && s_pin > 0.02f)
                add(best, kPin, 0.0f, s_pin);
            // A void run: yours alone in the bottom slot, why for its name.
            const float yours = s_void ? last : s_you - top + divider;
            const float yoursAlpha = s_void ? 1.0f : std::clamp(last + 1.0f - yours, 0.0f, 1.0f);
            const bool yoursShown = yoursAlpha > 0.02f;
            if (yoursShown)
                rows.push_back({down(yours), kYours,
                                s_void ? rowText(s_voidWhy, "", 0, 3, 0, 19.0f)
                                       : rowText(leaderboards::shortName(leaderboards::youName()), "", place + 1, 2, 0),
                                yoursAlpha, false});

            // The opening: each row up out of the meter, top first, the
            // divider as one of them.
            const float zTop = kFoot + down(last) + kRowTall + kPad + kBase;
            const float dividerY = kPad + kRowTall + (kRowGap + divider * kDivider) / 2.0f;
            std::vector<float> order;
            for (const Row &r : rows)
                order.push_back(r.y);
            if (divider > 0.02f)
                order.push_back(dividerY);
            std::sort(order.begin(), order.end());
            const auto risen = [&](float y, float z)
            {
                const auto n = std::find(order.begin(), order.end(), y) - order.begin();
                const float shown = Seconds(now - s_shownFrom).count();
                const float hidden = kFoot - kRowTall / 2.0f;
                return hidden + (z - hidden) * easeOut((shown - kRowsFrom - kRowApart * static_cast<float>(n)) / kRowUp);
            };
            std::array<bool, kYours + 1> used{};
            for (const Row &r : rows)
            {
                used[static_cast<size_t>(r.i)] = true;
                draw(rdram, ctx, runtime, r, risen(r.y, zTop - r.y - kRowTall / 2.0f));
            }
            for (size_t i = 0u; i < used.size(); ++i)
                if (!used[i])
                    setShowing(rdram, ctx, runtime, i, false);

            char call[96];
            const float dividerZ = zTop - dividerY;
            std::snprintf(call, sizeof call, "{run_overlay_divider %.2f %.2f}",
                          divider > 0.02f ? risen(dividerY, dividerZ) : dividerZ, s_void ? 0.0f : divider);
            runIfChanged(rdram, ctx, runtime, s_dividerShown, call);

            // Alone, each place you take flashes your row's purple brighter.
            // After the row is drawn, which sets its purple.
            if (alone && !s_void && place < s_flashPlace)
                s_flash = 1.0f;
            s_flashPlace = place;
            s_flash = std::max(0.0f, s_flash - dt / kFlash);
            std::snprintf(call, sizeof call, "{run_overlay_flash %.2f}", s_flash * s_flash);
            if (yoursShown)
                runIfChanged(rdram, ctx, runtime, s_flashShown, call);
        }

        // A run from its start: as the HUD comes up, and on a restart.
        void startRun()
        {
            s_void = false;
            s_notesTo = -1.0f;
            s_gems = 0;
            s_lastJudged = -1.0f;
            s_newBestShown = s_fullComboAsked = false;
            s_shownHeld = 0xffffu;
            s_shownCounts.fill(0xffffffffu);
            for (auto &count : s_counts)
                count = 0u;
            s_rows.fill({{}, -1e6f, 0.0f, false});
            s_dividerShown.clear();
            s_scrolling = s_opened = false;
            // You start below everyone.
            s_you = static_cast<float>(s_board.size());
            s_pin = s_flash = 0.0f;
            s_flashPlace = 0;
            s_flashShown.clear();
            s_shownFrom = s_frameAt = ps2x::host_clock::now();
        }

        struct HudEnterTag;
        void onHudEnter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            s_made = false;
            s_board.clear();
            script::run(rdram, ctx, runtime, "{run_overlay_enter}");
            startRun();
            args.restore(ctx);
        }

        // TrackPanel::Reset, as a song starts and on each restart (which
        // leaves the HUD up): a void run's restart is a new run.
        struct ResetTag;
        void onReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!s_made)
                return;
            const EntryArgs args(ctx);
            startRun();
            script::run(rdram, ctx, runtime, "{run_overlay_restart}");
            args.restore(ctx);
        }

        // NEW HIGH SCORE as your run passes your saved best, unless it is
        // void; FULL COMBO once the last gem's window closes, if the streak
        // is every gem (run_overlay_full_combo).
        void popups(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t score)
        {
            if (!s_newBestShown && !s_void)
                if (const auto best = savedBest(); best != s_board.end() && score > best->score)
                {
                    s_newBestShown = true;
                    script::run(rdram, ctx, runtime, "{run_overlay_popup run_overlay_new_best meter_slide}");
                }
            if (!s_fullComboAsked && s_gems > 0 && s_lastJudged >= 0.0f && s_now > s_lastJudged)
            {
                s_fullComboAsked = true;
                script::run(rdram, ctx, runtime, "{run_overlay_full_combo " + std::to_string(s_gems.load()) + "}");
            }
        }

        void inputs(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint16_t held = s_held.load();
            for (size_t i = 0u; i < kInputs.size(); ++i)
            {
                const uint16_t bit = input::kActions[kInputs[i]].button;
                const uint32_t count = s_counts[i].load();
                if (count == s_shownCounts[i] && (held & bit) == (s_shownHeld & bit))
                    continue;
                s_shownCounts[i] = count;
                script::run(rdram, ctx, runtime,
                            "{run_overlay_input " + std::to_string(i) + " " + std::to_string(count) +
                                ((held & bit) ? " TRUE}" : " FALSE}"));
            }
            s_shownHeld = held;
        }

        // Every row and the divider drawn afresh when they next show.
        void forgetDrawn()
        {
            for (Shown &shown : s_rows)
                shown.on = false;
            s_dividerShown.clear();
            s_flashShown.clear();
        }

        // Each frame of a song, as the HUD gives its score display its score.
        struct SetScoreTag;
        void onSetScore(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            if (!s_made)
                return;
            const uint32_t score = GPR_U32(ctx, 5);
            takeBoard();
            // The ladder setting off, the popups and the inputs still show.
            if (s_meters && settings::get(settings::kLadder) != settings::kLadderOff)
                ladder(rdram, ctx, runtime, score);
            else if (s_meters && std::any_of(s_rows.begin(), s_rows.end(), [](const Shown &row) { return row.on; }))
            {
                // Turned off in the song (the HUD page).
                forgetDrawn();
                script::run(rdram, ctx, runtime, "{run_overlay_clear}");
            }
            popups(rdram, ctx, runtime, score);
            inputs(rdram, ctx, runtime);
            args.restore(ctx);
        }

        // As the HUD hides its meters (the intro, the song's end, photo
        // mode) and shows them: all of this with them.
        struct SetMetersShowingTag;
        void onSetMetersShowing(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const bool showing = GPR_U32(ctx, 5) != 0u;
            if (showing == s_meters)
                return;
            s_meters = showing;
            if (!s_made)
                return;
            const EntryArgs args(ctx);
            forgetDrawn();
            script::run(rdram, ctx, runtime,
                        std::string("{run_overlay_meters ") + (showing ? "TRUE}" : "FALSE}"));
            args.restore(ctx);
        }

        // TrackWatcherImpl::CheckForSustainedNoteTimeout(float ms), each
        // poll: player 1's notes' span, and the song's time.
        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const int count = watcher.gems().size();
            if (watcher.track() != 0u || count == 0)
                return;
            const guest::GameGem first = watcher.gems()[0], last = watcher.gems()[count - 1];
            s_notesFrom = first.ms() - watcher.slop();
            s_notesTo = last.ms() + last.lengthMs() + watcher.slop();
            s_gems = count;
            s_lastJudged = last.ms() + watcher.slop();
            const uint32_t clocks = load<uint32_t>(rdram, s_addresses->theTaskMgr + 0x28u);
            s_now = load<float>(rdram, clocks + 0xcu) * 1000.0f;
        }

        // The ladder's rows are co-op's score frame, a chrome bevel round a
        // brass face, the number wheels' recess in its middle. Each HUD scene
        // with a score meter gains a copy a row (ro_frame<i>.mesh, each with
        // its own Mat to fade it), stood upright in the meter's space at the
        // frame's own size, and its Tex once a tint (ro_frame_<tint>.tex), the
        // brass recoloured for a row's medal.
        constexpr const char *kCoop = "hud/gen/coop_score.milo_ps2";
        constexpr const char *kFrameMesh = "score_frame.mesh", *kFrameMat = "coop_score_frame.mat",
                             *kFrameTex = "coop_score_frame.tex";
        struct Tint
        {
            const char *name;
            std::array<float, 3> rgb; // the brass's brightest
        };
        constexpr std::array<Tint, 5> kTints = {{{"gold", {240.0f, 170.0f, 40.0f}},
                                                 {"silver", {205.0f, 210.0f, 220.0f}},
                                                 {"bronze", {205.0f, 125.0f, 70.0f}},
                                                 {"chrome", {125.0f, 125.0f, 131.0f}},
                                                 {"purple", {160.0f, 70.0f, 255.0f}}}};

        // The frame's brass, wherever its palette has it, in `tint`'s hue,
        // its light and shade kept.
        void tintBrass(milo::Bytes &body, uint32_t version, const Tint &tint)
        {
            const auto tex = milo::readTex(body, version);
            const auto header = tex ? bitmap::read(body.data() + tex->bitmap, body.size() - tex->bitmap) : std::nullopt;
            if (!header)
                return;
            uint8_t *palette = body.data() + tex->bitmap + bitmap::kHeaderBytes;
            for (size_t c = 0; c < bitmap::paletteBytes(*header); c += 4u)
            {
                const int r = palette[c], g = palette[c + 1u], b = palette[c + 2u];
                if (r <= 100 || b >= g * 4 / 5 || r - b <= 40)
                    continue;
                const float lum = (0.3f * r + 0.59f * g + 0.11f * b) / 215.0f;
                for (size_t ch = 0; ch < 3u; ++ch)
                    palette[c + ch] = static_cast<uint8_t>(std::clamp(lum * tint.rgb[ch], 0.0f, 255.0f));
            }
        }

        // Where a Mesh 28's verts are: their count, then 48 bytes each (a
        // place, a normal, a colour and a uv), then a count of faces of
        // three shorts. The frame has 97 and 90.
        std::optional<size_t> meshVerts(const milo::Bytes &mesh)
        {
            for (size_t o = 113u; o + 8u <= mesh.size(); ++o)
            {
                const size_t n = milo::u32(mesh, o), end = o + 4u + 48u * n;
                if (n < 3u || n > 4096u || end + 4u > mesh.size())
                    continue;
                const size_t faces = milo::u32(mesh, end);
                if (faces >= 1u && faces <= 8192u && end + 4u + 6u * faces <= mesh.size())
                    return o;
            }
            return std::nullopt;
        }

        // The frame's mesh with its own place and turn baked out: its x
        // across as it was, its z (out of its face) toward the viewer (the
        // meter's -y), its y up (the meter's z); its transforms, local and
        // world (17 and 65 bytes in), left plain.
        bool upright(milo::Bytes &mesh)
        {
            const auto at = meshVerts(mesh);
            if (!at)
                return false;
            const float plain[12] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
            for (const size_t xfm : {17u, 65u})
                std::memcpy(mesh.data() + xfm, plain, sizeof plain);
            for (size_t v = 0; v < milo::u32(mesh, *at); ++v)
                for (const size_t field : {0u, 12u})
                {
                    uint8_t *p = mesh.data() + *at + 4u + 48u * v + field;
                    float was[3];
                    std::memcpy(was, p, sizeof was);
                    const float now[3] = {was[0], -was[2], was[1]};
                    std::memcpy(p, now, sizeof now);
                }
            return true;
        }

        // Whether `scene` gained the frames.
        bool addFrames(milo::Dir &scene)
        {
            if (!milo::find(scene, "BandStreakDisplay1") || milo::find(scene, "ro_frame0.mesh"))
                return false;
            const auto file = ark::readFile(0u, kCoop);
            const auto coop = file ? milo::read(*file) : std::nullopt;
            const milo::Bytes *mesh = coop ? milo::body(*coop, "Mesh", kFrameMesh) : nullptr;
            const milo::Bytes *mat = coop ? milo::body(*coop, "Mat", kFrameMat) : nullptr;
            const milo::Bytes *tex = coop ? milo::body(*coop, "Tex", kFrameTex) : nullptr;
            if (!mesh || !mat || !tex)
            {
                std::cerr << "[run_overlay] no co-op score frame in " << kCoop << std::endl;
                return false;
            }
            milo::Bytes stood = *mesh;
            if (!upright(stood) || !milo::replaceStr(stood, "NewBandScoreDisplay", ""))
            {
                std::cerr << "[run_overlay] co-op's score frame is not as GH2 has it" << std::endl;
                return false;
            }
            for (const Tint &tint : kTints)
            {
                milo::Bytes tinted = *tex;
                tintBrass(tinted, coop->version, tint);
                milo::add(scene, "Tex", std::string("ro_frame_") + tint.name + ".tex", std::move(tinted));
            }
            for (int i = 0; i <= kYours; ++i)
            {
                const std::string name = "ro_frame" + std::to_string(i);
                milo::Bytes rowMat = *mat, rowMesh = stood;
                milo::replaceStr(rowMat, kFrameTex, "ro_frame_chrome.tex");
                milo::replaceStr(rowMesh, kFrameMat, name + ".mat");
                milo::replaceStr(rowMesh, kFrameMesh, name + ".mesh");
                milo::add(scene, "Mat", name + ".mat", std::move(rowMat));
                milo::add(scene, "Mesh", name + ".mesh", std::move(rowMesh));
            }
            return true;
        }

        // From GH2's menu bank into its in-song one, which every game's songs
        // use (gh1/sound.cpp): FULL COMBO!'s sound, what entering a cheat
        // plays, and the save icon's tick (background_save.cpp), whose sample
        // a song's bank has, its own Sfx playing it 4 and 6 half steps down.
        void addSounds()
        {
            constexpr const char *kInSong = "sfx/gen/ingame_bank.milo_ps2";
            const auto menus = ark::readFile("sfx/gen/metagame_bank.milo_ps2"), song = ark::readFile(kInSong);
            const auto from = menus ? milo::read(*menus) : std::nullopt;
            auto to = song ? milo::read(*song) : std::nullopt;
            const milo::Bytes *sfx = from ? milo::body(*from, "Sfx", "cheat") : nullptr,
                              *sample = from ? milo::body(*from, "SynthSample", "cheat.wav") : nullptr,
                              *cash = from ? milo::body(*from, "Sfx", "cash_award.cue") : nullptr;
            if (!sfx || !sample || !cash || !to)
            {
                std::cerr << "[run_overlay] no menu sounds for a song" << std::endl;
                return;
            }
            milo::add(*to, "SynthSample", "cheat.wav", *sample);
            milo::add(*to, "Sfx", "cheat", *sfx);
            milo::add(*to, "Sfx", "cash_award.cue", *cash);
            ark::addFile(kInSong, milo::write(*to));
        }
    }

    bool pauseVoids(const std::string &screen)
    {
        return (screen == "pause_screen" || screen == "pause_controller_screen" || screen == "multi_pause_controller_screen") &&
               s_now >= s_notesFrom && s_now <= s_notesTo;
    }

    void voidRun(const std::string &why)
    {
        if (!std::exchange(s_void, true))
            s_voidWhy = why;
    }

    void pad(uint16_t pressed)
    {
        const uint16_t went = static_cast<uint16_t>(pressed & ~s_last);
        s_last = pressed;
        s_held = pressed;
        for (size_t i = 0u; i < kInputs.size(); ++i)
            if (went & input::kActions[kInputs[i]].button)
                ++s_counts[i];
    }

    void screen(const std::string &name)
    {
        if (pauseVoids(name))
            voidRun("PAUSED");
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        EntryHook<PollTag>::install(runtime, addresses.trackWatcherSustainTimeout, onPoll);
        // Every disc's HUD scenes: a career's song has its own game's.
        for (size_t disc = 0u; disc < ark::discs(); ++disc)
            for (const std::string &path : ark::paths(disc, "hud/gen/"))
                if (path.ends_with(".milo_ps2"))
                    ark::addFix(disc, path, [](std::vector<uint8_t> &file)
                                {
                                    if (auto scene = milo::read(file); scene && addFrames(*scene))
                                        file = milo::write(*scene);
                                });
        addSounds();
        setHudMessageColor("run_overlay_full_combo", "1 0.8 0.2");
        script::runWhenUiReady(kRunOverlayDta);
        locale::add("run_overlay_new_best", "NEW HIGH SCORE!");
        // Crowned both sides, so the popup's words stay centred.
        locale::add("run_overlay_full_combo", kCrownGlyph + std::string(" FULL COMBO! ") + kCrownGlyph);
        script::addCommand("run_overlay", command);
        EntryHook<HudEnterTag>::install(runtime, addresses.hudPanelEnter, onHudEnter);
        EntryHook<SetScoreTag>::install(runtime, addresses.bandScoreDisplaySetScore, onSetScore);
        EntryHook<SetMetersShowingTag>::install(runtime, addresses.hudPanelSetMetersShowing, onSetMetersShowing);
        EntryHook<ResetTag>::install(runtime, addresses.trackPanelReset, onReset);
    }
}
