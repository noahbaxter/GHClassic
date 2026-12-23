#include "ui/judgements.h"
#include "ui/hud_mode.h"

#include "gameplay/engine/hit_offset.h"
#include "gameplay/engine/tiers.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "milo/layout.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "render/camera.h"
#include "render/frame.h"
#include "render/pixel_font.h"
#include "save/profiles.h"
#include "save/save.h"
#include "script.h"
#include "settings/settings.h"
#include "ui/judgement_labels.h"

#include "runtime/host_clock.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <memory>
#include <string>
#include <tuple>

namespace gh2::judgements
{
    namespace
    {
        using namespace tiers;
        // Fade in, hold, fade out, ms; its half height, the numbers' and the
        // middle in clip space (y down): one player's over the rock meter's
        // middle, two players' under each score meter. Across is as at 16:9,
        // and further out on a narrower screen, as the HUD's meters are.
        constexpr float kIn = 50.0f, kHold = 250.0f, kOut = 100.0f;
        constexpr float kHeight = 0.065f, kText = 0.05f, kOneX = 0.565f, kOneY = 0.06f, kTwoX = 0.505f, kTwoY = 0.01f;
        // The rock meter's right edge, which a long label ends on at most.
        constexpr float kMeterRight = 0.74f;
        // Two players': the label smaller, between the game's popups (co-op's
        // span both) and the highway, and the numbers on its inner side, the meter's
        // edge and their height.
        constexpr float kTwoSize = 0.8f, kTwoMeter = 0.37f, kTwoNumbersY = -0.53f;
        // From the label's middle down to the star power tube's top, and
        // across to the right edge of its glass: the numbers sit as far above
        // the label as the tube is below it, or just over the tube when alone.
        constexpr float kTube = 0.16f, kTubeRight = 0.104f, kNearTube = 0.035f;

        constexpr int kPlayers = 2;
        struct Popup
        {
            int label = -1;
            uint64_t at = 0;
        };
        Popup s_popups[kPlayers];
        Tally s_tally[kPlayers];
        float s_last[kPlayers] = {}; // the latest hit's offset
        int s_numPlayers = 1;
        bool s_over = false; // the song won or lost: its message has the screen
        int s_held = -1;     // a label held up for a look, at its largest
        float s_heldMs = 0.0f;
        int32_t s_ended[kPlayers] = {-1, -1}; // the sustain last judged
        // Whether each player's labels show: their profile's own, a guest's
        // kept apart, else the setting's. Read as a song starts and as the
        // row is changed, not each frame.
        bool s_shown[kPlayers] = {};
        bool s_ms[kPlayers] = {}; // the offsets, read with them
        bool storedShown(int seat)
        {
            return save::seatPref(seat, "judgements").value_or(settings::get(settings::kJudgements)) != 0;
        }
        void storeShown(int seat, bool on) { save::keepSeatPref(seat, "judgements", on ? 1 : 0); }
        void readShown(int seat)
        {
            s_shown[seat] = storedShown(seat);
            s_ms[seat] = hud_mode::ms(seat);
        }
        const Addresses *s_addresses = nullptr;

        // The watcher each player's presses go to (BeatMatcher's): GH2 also
        // runs the other part's watcher, unplayed, under player 0.
        uint32_t s_played[kPlayers] = {};
        int guitarPlayer(const guest::TrackWatcherImpl &watcher)
        {
            const int p = watcher.player();
            return p >= 0 && p < kPlayers && s_played[p] == watcher.address ? p : -1;
        }

        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::BeatMatcher matcher(rdram, GPR_U32(ctx, 4));
            const guest::TrackWatcherImpl watcher(rdram, matcher.swingWatcher());
            if (watcher.address && watcher.vtable() == s_addresses->guitarWatcherVtable && watcher.player() >= 0 &&
                watcher.player() < kPlayers)
                s_played[watcher.player()] = watcher.address;
        }

        // The game's clock, as menus' repeat is: a recording or a --speed
        // run shows a label as long as a player sees it.
        uint64_t nowNs()
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             ps2x::host_clock::now().time_since_epoch())
                                             .count());
        }

        void show(int player, Label label)
        {
            if (player < 0 || player >= kPlayers)
                return;
            s_popups[player] = {label, nowNs()};
        }

        // A label that is no hit's: a miss or a sustain's end.
        void count(int player, Label label)
        {
            if (player < 0 || player >= kPlayers)
                return;
            ++s_tally[player].counts[label];
            show(player, label);
        }

        void onHit(int player, float offset)
        {
            if (player < 0 || player >= kPlayers)
                return;
            s_tally[player].hit(offset);
            s_last[player] = offset;
            show(player, of(offset));
        }

        // Drawn from the start on a thread of its own, ready well before a song.
        std::shared_future<Sheet> s_sheet;

        void quad(MeshData &mesh, float x0, float y0, float x1, float y1, const float uv[4], float alpha,
                  float shade = 1.0f)
        {
            const auto at = static_cast<uint16_t>(mesh.verts.size());
            const float px[4] = {x0, x0, x1, x1}, py[4] = {y0, y1, y0, y1};
            for (int i = 0; i < 4; ++i)
            {
                Vertex v{};
                v.pos[0] = px[i];
                v.pos[1] = py[i];
                v.pos[2] = 1.0f;
                v.color[0] = v.color[1] = v.color[2] = shade;
                v.color[3] = alpha;
                v.uv[0] = uv[i < 2 ? 0 : 2];
                v.uv[1] = uv[i % 2 == 0 ? 1 : 3];
                mesh.verts.push_back(v);
            }
            for (const uint16_t i : {0, 1, 2, 2, 1, 3})
                mesh.indices.push_back(static_cast<uint16_t>(at + i));
        }

        // `text` in the pixel font, left edge at x, centred on y, a pixel `px`
        // high, white over a dark shadow.
        // A glyph's cell in font pixels, its 5 and one of room; a space is narrower.
        int advance(char c) { return c == ' ' ? 4 : 6; }
        float textWidth(const char *text, float px, float across)
        {
            int n = -1;
            for (int i = 0; text[i]; ++i)
                n += advance(text[i]);
            return n * px * across;
        }
        void text(MeshData &mesh, const char *text, float x, float y, float px, float across, float alpha)
        {
            const float uv[4] = {};
            for (const auto &[dx, dy, shade] : {std::tuple{0.6f, 0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}})
                for (int i = 0, at = 0; text[i]; at += advance(text[i++]))
                    if (const pixel_font::Glyph *g = pixel_font::find(text[i]))
                        for (int r = 0; r < 7; ++r)
                            for (int c = 0; c < 5; ++c)
                                if (g->rows[r] & (0x10u >> c))
                                {
                                    const float x0 = x + (at + c + dx) * px * across, y0 = y + (r - 3.5f + dy) * px;
                                    quad(mesh, x0, y0, x0 + px * across, y0 + px, uv, alpha, shade);
                                }
        }

        void draw()
        {
            if (s_over || !(s_shown[0] || s_shown[1] || s_ms[0] || s_ms[1]))
                return;
            const Sheet &sheet = s_sheet.get();
            Frame &frame = building();
            const float across = 1.0f / frame.displayAspect;
            const uint64_t now = nowNs();
            auto labels = std::make_shared<MeshData>(), numbers = std::make_shared<MeshData>();
            labels->transient = numbers->transient = true;
            const float px = kText / 9.0f, line = 10.0f * px;
            for (int p = 0; p < std::min(s_numPlayers, kPlayers); ++p)
            {
                const bool two = s_numPlayers > 1;
                const bool shown = s_shown[p];
                // One player's meters are placed as at 16:9 and stand further
                // out on a narrower screen; two players' are where they are.
                const float wide = two ? 1.0f : 16.0f / 9.0f * across;
                const float x = (two ? (p == 0 ? -kTwoX : kTwoX) : kOneX) * wide;
                const float y = two ? kTwoY : kOneY;
                // The last hit over the song's average: two players', over the
                // label; one's, on top of the label, else just over the tube,
                // both ending in MS on the tube glass's right edge.
                const bool held = s_held >= 0;
                if (s_ms[p] && (held || s_tally[p].hits > 0))
                {
                    char last[16], mean[16];
                    std::snprintf(last, sizeof last, "%+d MS", static_cast<int>(std::lround(held ? s_heldMs : s_last[p])));
                    std::snprintf(mean, sizeof mean, "AVG %+.1f MS",
                                  held ? s_heldMs : s_tally[p].offsets / s_tally[p].hits);
                    // Two players': beside the score meter, on its inner side,
                    // where there is room at any width.
                    const float narrow = 16.0f / 9.0f * across - 1.0f; // 0 at 16:9, a third at 4:3
                    const float edge = two ? (p == 0 ? -kTwoMeter : kTwoMeter - 0.135f * narrow) : x + kTubeRight * wide;
                    const float bottom = two ? kTwoNumbersY : (shown ? y - kTube : y + kTube - kNearTube) - 3.5f * px;
                    const bool left = two && p == 0;
                    const float lastX = left ? edge : edge - textWidth(last, px, across);
                    const float meanX = left ? edge : edge - textWidth(mean, px, across);
                    text(*numbers, last, lastX, bottom - line, px, across, 1.0f);
                    text(*numbers, mean, meanX, bottom, px, across, 1.0f);
                }
                const Popup &up = s_popups[p];
                const float t = static_cast<float>(now - up.at) / 1.0e6f;
                if (!shown || (!held && (up.label < 0 || t > kIn + kHold + kOut)))
                    continue;
                const float alpha =
                    held ? 1.0f : std::clamp(t < kIn ? t / kIn : 1.0f - (t - kIn - kHold) / kOut, 0.0f, 1.0f);
                const float pop = 1.0f + 0.2f * (held ? 1.0f : std::max(0.0f, 1.0f - t / kIn));
                const auto &r = sheet.places[held ? s_held : up.label];
                const float h = kHeight * pop * (two ? kTwoSize : 1.0f), w = h * r[2] / r[3] * across;
                const float across1 = 1.0f / sheet.texture->width, down1 = 1.0f / sheet.texture->height;
                const float uv[4] = {r[0] * across1, r[1] * down1, (r[0] + r[2]) * across1, (r[1] + r[3]) * down1};
                const float middle = two ? x : std::min(x, kMeterRight * wide - w);
                quad(*labels, middle - w, y - h, middle + w, y + h, uv, alpha);
            }
            for (const auto &[mesh, tex] : {std::pair{labels, sheet.texture}, {numbers, std::shared_ptr<const TextureData>()}})
            {
                if (mesh->verts.empty())
                    continue;
                DrawCall call;
                call.mesh = mesh;
                call.screen = true;
                call.camera = internCamera(Camera{});
                call.world = identity();
                call.lightWorld = identity();
                call.material.blend = milo::mat::kBlendSrcAlpha;
                call.material.zMode = milo::mat::kZDisable;
                call.material.prelit = true;
                call.material.texWrap = false;
                call.material.texture = tex;
                frame.draws.push_back(call);
            }
        }

        struct EndTag;
        void onEndDrawing(uint8_t *, R5900Context *, PS2Runtime *) { draw(); }

        // As a song starts or starts over, a restart too.
        struct HudResetTag;
        void onHudReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            script::run(rdram, ctx, runtime, "{ghc_judgements start {game num_players}}");
            args.restore(ctx);
        }

        struct GameOverTag;
        void onGameOver(uint8_t *, R5900Context *, PS2Runtime *) { s_over = true; }

        // Left for the menus, a song quit too: nothing of it drawn over them.
        struct LeftTag;
        void onLeft(uint8_t *, R5900Context *, PS2Runtime *) { s_over = true; }

        // TrackWatcherImpl::OnPass(float ms, int gem): a note gone by unplayed.
        struct PassTag;
        void onPass(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const int player = guitarPlayer(watcher);
            count(player, kMissed);
            if (player >= 0 && !watcher.gems()[static_cast<int32_t>(GPR_U32(ctx, 5))].noSustain())
                s_tally[player].sustain(0.0);
        }

        // TrackWatcherImpl::SendReleaseGem(float ms, int gem, float ms left):
        // a sustain let go, early when more is left than counts as its end.
        struct ReleaseTag;
        void onRelease(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int player = guitarPlayer(guest::TrackWatcherImpl(rdram, GPR_U32(ctx, 4)));
            if (player < 0)
                return;
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const auto gem = static_cast<int32_t>(GPR_U32(ctx, 5));
            if (watcher.gems()[gem].noSustain())
                return;
            s_ended[player] = gem;
            const float left = ctx->f[13], length = watcher.gems()[gem].lengthMs();
            const bool early = left > static_cast<float>(settings::get(settings::kSustainReleaseMs));
            s_tally[player].sustain(early && length > 0.0f ? std::clamp(1.0f - left / length, 0.0f, 1.0f) : 1.0f);
            count(player, early ? kDropped : kHeld);
        }

        // CheckForSustainedNoteTimeout: a sustain that runs out held ends
        // here without a release.
        PS2Runtime::RecompiledFunction s_timeout = nullptr;
        void timeout(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const int32_t held = watcher.sustained();
            callOriginal(rdram, ctx, runtime, s_addresses->trackWatcherSustainTimeout, s_timeout);
            const int player = guitarPlayer(watcher);
            if (held >= 0 && watcher.sustained() != held && player >= 0 && s_ended[player] != held &&
                !watcher.gems()[held].noSustain())
            {
                s_ended[player] = held;
                s_tally[player].sustain(1.0);
                count(player, kHeld);
            }
        }

        // How a full combo still alive stands, while judgements show: 3 every
        // hit judgement 1, 2 every one 2 or better, else 1; sustains all held.
        int run(int player)
        {
            if (player < 0 || player >= kPlayers || !s_shown[player])
                return 1;
            return static_cast<int>(s_tally[player].clear());
        }

        // {ghc_judgements start <players>}, {ghc_judgements shown <seat> [on]}
        // (whether the seat's player has labels, Game Settings' row),
        // {ghc_judgements run <player>} (run),
        // {ghc_judgements count <label> [player]}, {ghc_judgements accuracy},
        // {ghc_judgements offset},
        // <label> its key in tiers.h, {ghc_judgements name <label>} its words,
        // {ghc_judgements show <label> [ms]}: player 1's, for a look at it; with
        // ms, a hit of that offset, its label from the cutoffs.
        // {ghc_judgements hold <label> <ms>}: every player's up and at its
        // largest until {ghc_judgements hold off}, to check what it covers.
        script::Node command(const script::Call &call)
        {
            if (call.symbol(1) == "start")
            {
                s_numPlayers = std::max(1, static_cast<int>(call.number(2)));
                s_over = false;
                for (int p = 0; p < kPlayers; ++p)
                {
                    s_tally[p] = {};
                    s_popups[p] = {};
                    s_ended[p] = -1;
                    readShown(p);
                }
                return {};
            }
            if (call.symbol(1) == "refresh")
            {
                for (int p = 0; p < kPlayers; ++p)
                    readShown(p);
                return {};
            }
            if (call.symbol(1) == "shown")
            {
                const int seat = std::clamp(static_cast<int>(call.number(2)), 0, kPlayers - 1);
                if (call.size() > 3)
                {
                    storeShown(seat, call.number(3) != 0.0f);
                    readShown(seat);
                }
                return {storedShown(seat) ? 1u : 0u, script::kInt};
            }
            if (call.symbol(1) == "run")
                return {static_cast<uint32_t>(run(static_cast<int>(call.number(2)))), script::kInt};
            // Player 1's, for the breakdown, whole numbers as its sprintf takes:
            // hundredths of a percent, the mean in tenths of a ms.
            if (call.symbol(1) == "accuracy")
                return {s_tally[0].accuracy(), script::kInt};
            if (call.symbol(1) == "offset")
            {
                const Tally &t = s_tally[0];
                const long tenths = t.hits > 0 ? std::lround(10.0 * t.offsets / t.hits) : 0l;
                return {static_cast<uint32_t>(static_cast<int32_t>(tenths)), script::kInt};
            }
            const std::string key = call.symbol(2);
            const auto judgement = std::find_if(std::begin(kJudgements), std::end(kJudgements),
                                                [&](const Judgement &j) { return key == j.key; });
            if (judgement == std::end(kJudgements))
            {
                if (call.symbol(1) == "hold")
                    s_held = -1;
                return script::floatNode(-1.0f);
            }
            const auto label = static_cast<size_t>(judgement - std::begin(kJudgements));
            if (call.symbol(1) == "name")
                return call.word(judgement->name);
            if (call.symbol(1) == "hold")
            {
                s_held = static_cast<int>(label);
                s_heldMs = call.number(3);
            }
            else if (call.symbol(1) == "show" && call.size() > 3)
                onHit(0, call.number(3));
            else if (call.symbol(1) == "show")
                count(0, static_cast<Label>(label));
            else if (call.symbol(1) == "count")
            {
                int n = 0;
                for (int p = 0; p < kPlayers; ++p)
                    if (call.size() < 4 || p == static_cast<int>(call.number(3)))
                        n += s_tally[p].counts[label];
                return script::floatNode(static_cast<float>(n));
            }
            return {};
        }
    }

    tiers::Tally tally(int player)
    {
        return player >= 0 && player < kPlayers ? s_tally[player] : tiers::Tally{};
    }

    // After native_rnd's, so it draws before the frame is published.
    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_sheet = std::async(std::launch::async, drawSheet).share();
        s_addresses = &addresses;
        hit_offset::onOffset = onHit;
        script::addCommand("ghc_judgements", command);
        EntryHook<EndTag>::install(runtime, addresses.psRndEndDrawing, onEndDrawing);
        EntryHook<HudResetTag>::install(runtime, addresses.hudPanelReset, onHudReset);
        EntryHook<GameOverTag>::install(runtime, addresses.hudPanelOnGameOver, onGameOver);
        EntryHook<LeftTag>::install(runtime, addresses.gamePanelExit, onLeft);
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<PassTag>::install(runtime, addresses.trackWatcherOnPass, onPass);
        EntryHook<ReleaseTag>::install(runtime, addresses.trackWatcherSendReleaseGem, onRelease);
        replaceKeeping(runtime, addresses.trackWatcherSustainTimeout, timeout, s_timeout);
    }
}
