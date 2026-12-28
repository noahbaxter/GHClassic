#include "ui/background_save.h"

#include "content/card.h"
#include "content/games.h"
#include "disc/ark.h"
#include "formats/ps2_icon.h"
#include "guest.h"
#include "hook.h"
#include "milo/layout.h"
#include "milo/milo.h"
#include "render/texture_store.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "render/camera.h"
#include "render/frame.h"
#include "script.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <utility>

namespace gh2::background_save
{
    namespace
    {
        // The icon's height and its gap to the picture's edges, of the
        // picture's height; the least it stays up and its fades, in UI
        // seconds.
        constexpr float kHeight = 0.13f, kEdge = 0.05f, kLeast = 3.0f, kFade = 0.25f;
        // Its turn: the guitar pickers' way, about the upright the other way
        // round from the eye (guitar_single.tnm, as campaigns.dta's
        // case_spin turns the cases), half as fast again.
        constexpr float kDegreesASecond = -135.0f;

        // The board's answer (all in UI seconds): the least the icon turns
        // before it, the longest it waits for one (past board_client's own
        // minute), its spin up to kFast times its turn over kWind, and how
        // long the answer stays.
        constexpr float kLeastWait = 1.0f, kMostWait = 65.0f, kWind = 0.35f, kFast = 7.0f, kHold = 2.2f;
        // The checkbox's square, of the picture's height; how far down of
        // the icon's middle, in 1080ths.
        constexpr float kBox = 0.104f, kBoxDown = 4.0f;
        // From one seat's icon's middle to the next's, of half the height.
        constexpr float kApart = 0.3f;
        // After the turn into it: the tick's springy landing (overshooting
        // about 20 degrees, still within a degree when it rests); the
        // cross's flat one, then its head shake, 5 1080ths each way and
        // gone in 0.35 s. Each one's sound once it faces out.
        constexpr float kSpring = 22.0f, kDamping = 0.45f, kFlat = 26.4f;
        constexpr float kTickLands = 0.08f, kCrossLands = 0.15f;
        constexpr float kShake = 5.0f, kShakeRate = 45.0f, kShakeFor = 0.35f;
        // Seconds after the turn into the box when it has come to rest (the
        // cross's shake is over): the newspaper's words wait for it.
        constexpr float kLands = 0.35f;

        const Addresses *s_addresses = nullptr;
        bool s_busy = false;
        float s_shown = -1.0f;  // its seconds up so far, -1 while down
        float s_startAt = 0.0f; // s_shown when the last save began
        float s_doneAt = -1.0f; // s_shown when it began to go
        float s_lastNow = 0.0f;
        std::string s_game;

        // A seat's icon, the first's a save's too: its turn, in degrees (180
        // faces out), and the board's answer, by s_shown: waited on since, in
        // from (once it has turned kLeastWait), and the icon's turn into the
        // checkbox at; the last two -1 till they come.
        struct Turning
        {
            float angle = 0.0f;
            bool waiting = false, sounded = false, accepted = false;
            float waitAt = 0.0f, answerAt = -1.0f, turnedAt = -1.0f;

            bool answered() const { return answerAt >= 0.0f; }
        };
        std::array<Turning, 2> s_seats;

        struct Model
        {
            ps2_icon::Icon icon;
            std::shared_ptr<const TextureData> texture;
            std::array<float, 3> centre{};
            float scale = 1.0f; // to kHeight tall
        };

        float uiSeconds(uint8_t *rdram)
        {
            return load<float>(rdram, load<uint32_t>(rdram, s_addresses->theTaskMgr + 0x28u) + 0x34u);
        }

        // A game's own save icon off its disc, GH2's for one with none. One
        // too big for a mesh's 16-bit indices is none.
        const Model *model(const std::string &game)
        {
            static std::map<std::string, std::optional<Model>> s_models;
            const auto kept = s_models.find(game);
            if (kept != s_models.end())
                return kept->second ? &*kept->second : game != "gh2" ? model("gh2") : nullptr;
            std::optional<Model> made;
            const std::optional<size_t> disc = game == "gh2" ? std::optional<size_t>(0u) : games::disc(game);
            const auto file = disc ? content::cardIcon(*disc) : std::nullopt;
            auto icon = file ? ps2_icon::parse(*file) : std::nullopt;
            if (icon && icon->normals.size() <= 0xffffu)
            {
                Model m;
                auto data = std::make_shared<TextureData>();
                data->width = data->height = ps2_icon::kTextureSide;
                data->rgba = std::move(icon->rgba);
                m.texture = std::move(data);
                std::array<float, 3> lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
                for (const auto &p : icon->shapes[0])
                    for (int i = 0; i < 3; ++i)
                    {
                        lo[i] = std::min(lo[i], p[i]);
                        hi[i] = std::max(hi[i], p[i]);
                    }
                for (int i = 0; i < 3; ++i)
                    m.centre[i] = (lo[i] + hi[i]) * 0.5f;
                m.scale = 2.0f * kHeight / std::max(hi[1] - lo[1], 1e-3f);
                std::cerr << "[save] " << game << "'s card icon: " << icon->shapes.size() << " shapes, "
                          << icon->normals.size() << " vertices" << std::endl;
                m.icon = std::move(*icon);
                made = std::move(m);
            }
            else if (game == "gh2")
                std::cerr << "[save] no card icon to show" << std::endl;
            s_models[game] = std::move(made);
            return model(game);
        }

        // The theme's icon up, now up kLeast from here; one already up stays.
        void raise(const std::string &theme)
        {
            s_game = theme;
            if (s_shown < 0.0f)
            {
                s_shown = 0.0f;
                // Already turning as it fades in, facing straight out once whole.
                s_seats.fill({.angle = 180.0f - kFade * kDegreesASecond});
            }
            s_startAt = s_shown;
            s_doneAt = -1.0f;
        }

        // {ghc_save_start <theme>}: a save begins, its icon the theme's game's.
        script::Node start(const script::Call &call)
        {
            raise(call.symbol(1));
            s_busy = true;
            return {};
        }

        // Straight alpha, `src` over `dst`.
        void over(uint8_t *dst, const float src[4])
        {
            const float da = dst[3] / 255.0f, a = src[3] + da * (1.0f - src[3]);
            for (int i = 0; i < 3; ++i)
                dst[i] = static_cast<uint8_t>(
                    std::lround(a > 0.0f ? (src[i] * src[3] + dst[i] / 255.0f * da * (1.0f - src[3])) / a * 255.0f : 0.0f));
            dst[3] = static_cast<uint8_t>(std::lround(a * 255.0f));
        }

        // A Tex off GH2's disc, or null.
        std::shared_ptr<TextureData> discTex(const std::string &scene, const std::string &name)
        {
            const auto file = ark::readFile(0u, scene);
            const auto dir = file ? milo::read(*file) : std::nullopt;
            const milo::Bytes *body = dir ? milo::body(*dir, "Tex", name) : nullptr;
            return body ? textures::decodeTex(*body, dir->version, true) : nullptr;
        }

        // The checkbox's face, square: GH2's menu checkbox (checkbox_off)
        // white, a soft shadow under it, a dark well in it so the mark reads
        // on any wall, and the mark at the box's own line weight: a green
        // tick, its last stroke out past the top right corner, or a red
        // cross inside.
        std::shared_ptr<const TextureData> boxFace(bool tick)
        {
            constexpr int kSide = 128;
            constexpr float kMargin = 0.14f, kLine = 0.115f;
            auto face = std::make_shared<TextureData>();
            face->width = face->height = kSide;
            face->rgba.assign(kSide * kSide * 4u, 0u);
            const int m = static_cast<int>(kSide * kMargin), inner = kSide - 2 * m;
            // The outline's coverage at a point of the face, bilinear.
            const auto box = discTex("ui/gen/checkbox.milo_ps2", "checkbox_off.tex");
            const auto outline = [&](float x, float y)
            {
                if (!box || x < m || y < m || x >= m + inner || y >= m + inner)
                    return 0.0f;
                const float u = (x - m) / inner * box->width - 0.5f, v = (y - m) / inner * box->height - 0.5f;
                const int x0 = std::clamp(static_cast<int>(std::floor(u)), 0, static_cast<int>(box->width) - 1),
                          y0 = std::clamp(static_cast<int>(std::floor(v)), 0, static_cast<int>(box->height) - 1);
                const int x1 = std::min(x0 + 1, static_cast<int>(box->width) - 1),
                          y1 = std::min(y0 + 1, static_cast<int>(box->height) - 1);
                const float fx = std::clamp(u - x0, 0.0f, 1.0f), fy = std::clamp(v - y0, 0.0f, 1.0f);
                const auto at = [&](int px, int py) { return box->rgba[(py * box->width + px) * 4u + 3u] / 255.0f; };
                return (at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy;
            };
            // Shadow: the outline down and right a little, blurred.
            constexpr int kBlur = 3;
            const float dx = 2.0f * kSide / 112.0f, dy = 4.0f * kSide / 112.0f;
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x)
                {
                    float sum = 0.0f;
                    for (int j = -kBlur; j <= kBlur; ++j)
                        for (int i = -kBlur; i <= kBlur; ++i)
                            sum += outline(x - dx + i + 0.5f, y - dy + j + 0.5f);
                    const float s[4] = {0.0f, 0.0f, 0.0f, 0.55f * sum / ((2 * kBlur + 1) * (2 * kBlur + 1))};
                    over(&face->rgba[(y * kSide + x) * 4u], s);
                }
            const std::array<float, 3> tint = tick ? std::array{40.0f, 200.0f, 70.0f} : std::array{235.0f, 50.0f, 55.0f};
            using Line = std::array<float, 4>;
            const std::vector<Line> marks =
                tick ? std::vector<Line>{{0.26f, 0.52f, 0.44f, 0.72f}, {0.44f, 0.72f, 0.86f, 0.12f}}
                     : std::vector<Line>{{0.3f, 0.29f, 0.71f, 0.72f}, {0.71f, 0.29f, 0.3f, 0.72f}};
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x)
                {
                    uint8_t *px = &face->rgba[(y * kSide + x) * 4u];
                    const float cx = x + 0.5f, cy = y + 0.5f;
                    if (cx > m + 4 && cx < kSide - m - 4 && cy > m + 4 && cy < kSide - m - 4)
                    {
                        const float well[4] = {12 / 255.0f, 12 / 255.0f, 14 / 255.0f, 120 / 255.0f};
                        over(px, well);
                    }
                    const float white[4] = {245 / 255.0f, 245 / 255.0f, 245 / 255.0f, outline(cx, cy)};
                    over(px, white);
                    // The mark: round-ended strokes, their edges a pixel soft.
                    float near = 1e9f;
                    for (const Line &l : marks)
                    {
                        const float ax = l[0] * kSide, ay = l[1] * kSide, bx = l[2] * kSide, by = l[3] * kSide;
                        const float ex = bx - ax, ey = by - ay;
                        const float t = std::clamp(((cx - ax) * ex + (cy - ay) * ey) / (ex * ex + ey * ey), 0.0f, 1.0f);
                        near = std::min(near, std::hypot(cx - ax - ex * t, cy - ay - ey * t));
                    }
                    const float mark[4] = {tint[0] / 255.0f, tint[1] / 255.0f, tint[2] / 255.0f,
                                           std::clamp(kLine * kSide * 0.5f - near + 0.5f, 0.0f, 1.0f)};
                    over(px, mark);
                }
            return face;
        }

        // A mesh in clip space over all that is drawn so far.
        void drawOver(Frame &frame, std::shared_ptr<const MeshData> mesh, std::shared_ptr<const TextureData> texture,
                      uint32_t blend)
        {
            DrawCall call;
            call.mesh = std::move(mesh);
            call.screen = true;
            call.camera = internCamera(Camera{});
            call.world = identity();
            call.lightWorld = identity();
            call.material.blend = blend;
            call.material.zMode = ::milo::mat::kZDisable;
            call.material.prelit = true;
            call.material.texWrap = false;
            call.material.texture = std::move(texture);
            frame.draws.push_back(call);
        }

        // A face-on square of `tex` in clip space, `wide` of its height
        // across (an edge-on turn's squash), its colour times `color`.
        void square(Frame &frame, const std::shared_ptr<const TextureData> &tex, float x, float y, float tall,
                    float wide, const std::array<float, 4> &color, uint32_t blend)
        {
            if (!tex)
                return;
            const float hx = tall * 0.5f * wide / frame.displayAspect, hy = tall * 0.5f;
            auto mesh = std::make_shared<MeshData>();
            mesh->transient = true;
            const float corners[4][4] = {{-1, -1, 0, 0}, {1, -1, 1, 0}, {1, 1, 1, 1}, {-1, 1, 0, 1}};
            for (const auto &c : corners)
            {
                Vertex v{};
                v.pos[0] = x + c[0] * hx;
                v.pos[1] = y + c[1] * hy;
                v.pos[2] = 1.0f;
                for (int i = 0; i < 4; ++i)
                    v.color[i] = color[i];
                v.uv[0] = c[2];
                v.uv[1] = c[3];
                mesh->verts.push_back(v);
            }
            mesh->indices = {0, 1, 2, 0, 2, 3};
            drawOver(frame, mesh, tex, blend);
        }

        struct SaveData2Tag;
        void onSaveData2(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!s_busy)
                return;
            s_busy = false;
            const EntryArgs args(ctx);
            script::run(rdram, ctx, runtime, "{ghc_saved " + std::to_string(static_cast<int32_t>(args.a[0])) + "}");
            args.restore(ctx);
        }

        // Where the shapes stand `t` seconds in: the browser's morph, a shape
        // a frame length's worth of 60ths, back round to the first.
        std::array<float, 3> position(const ps2_icon::Icon &icon, size_t v, float t)
        {
            const size_t count = icon.shapes.size();
            if (count == 1u || icon.frameLength == 0u)
                return icon.shapes[0][v];
            const float per = static_cast<float>(icon.frameLength) / 60.0f / std::max(icon.speed, 1e-3f) / count;
            const float at = std::fmod(t / per, static_cast<float>(count));
            const size_t a = static_cast<size_t>(at) % count, b = (a + 1u) % count;
            const float f = at - std::floor(at);
            std::array<float, 3> p{};
            for (int i = 0; i < 3; ++i)
                p[i] = icon.shapes[a][v][i] * (1.0f - f) + icon.shapes[b][v][i] * f;
            return p;
        }

        // The checkbox, `v` seconds after the icon turned into it: its turn
        // in (radians from facing out), its shake (1080ths across), and its
        // spark behind (0 to 1 through its life, outside that none).
        struct Box
        {
            float turn = 0.0f, shake = 0.0f, spark = -1.0f;
        };
        Box box(float v, bool tick)
        {
            constexpr float kEdgeOn = 1.5707964f;
            Box b;
            if (tick)
            {
                const float ring = kSpring * std::sqrt(1.0f - kDamping * kDamping);
                b.turn = kEdgeOn * std::exp(-kDamping * kSpring * v) * std::cos(ring * v);
                b.spark = (v - kTickLands + 0.06f) / 0.6f;
            }
            else
            {
                // Critically damped, still turning at the spin's speed at first.
                const float speed = -kDegreesASecond * kFast * 0.017453293f;
                b.turn = (kEdgeOn + (kFlat * kEdgeOn - speed) * v) * std::exp(-kFlat * v);
                const float w = v - kCrossLands;
                if (w > 0.0f)
                    b.shake = kShake * std::sin(w * kShakeRate) * std::clamp(1.0f - w / kShakeFor, 0.0f, 1.0f);
            }
            if (v > kTickLands && std::fabs(b.turn) < 0.017453293f)
                b.turn = 0.0f; // at rest: no creep
            return b;
        }

        // The checkbox the icon has turned into, its middle at the icon's,
        // with its sound as it lands.
        void drawBox(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, Frame &frame, Turning &its, float cx, float cy,
                     float alpha)
        {
            const bool tick = its.accepted;
            const float v = s_shown - its.turnedAt;
            const Box b = box(v, tick);
            if (!its.sounded && v >= (tick ? kTickLands : kCrossLands))
            {
                its.sounded = true;
                const R5900Context saved = *ctx;
                script::run(rdram, ctx, runtime,
                            // The store's buy (career.dta): cash_award is in
                            // the song's bank, cash_award.cue in the menus';
                            // only the loaded one plays.
                            tick ? "{play_sfx cash_award} {play_sfx cash_award.cue}" : "{play_sfx button_error}");
                *ctx = saved;
            }
            const float px = 2.0f / 1080.0f;
            const float x = cx + b.shake * px / frame.displayAspect, y = cy + kBoxDown * px;
            if (b.spark >= 0.0f && b.spark <= 1.0f)
            {
                // GH2's comic spark (track.milo's spark2), green, in fast
                // behind the box, a beat, and gone.
                static const std::shared_ptr<const TextureData> s_spark =
                    discTex("track/gen/track.milo_ps2", "spark2.tex");
                const float grow = 1.0f - std::pow(1.0f - std::clamp(b.spark / 0.18f, 0.0f, 1.0f), 3.0f);
                const float fade = std::clamp((1.0f - b.spark) / 0.45f, 0.0f, 1.0f) * 0.9f * alpha;
                square(frame, s_spark, x, y, 2.0f * kBox * (0.8f + 0.75f * grow), 1.0f, {0.55f, 1.0f, 0.5f, fade},
                       ::milo::mat::kBlendSrcAlphaAdd);
            }
            static const std::shared_ptr<const TextureData> s_cross = boxFace(false), s_tick = boxFace(true);
            square(frame, tick ? s_tick : s_cross, x, y, 2.0f * kBox, std::fabs(std::cos(b.turn)), {1.0f, 1.0f, 1.0f, alpha},
                   ::milo::mat::kBlendSrcAlpha);
        }

        // The spin over `dt`: its own speed, then up to kFast times it once
        // the answer is in, turning into the checkbox at its next edge on.
        void spin(Turning &its, float dt)
        {
            const bool turning = its.answered() && its.turnedAt < 0.0f;
            float speed = 1.0f;
            if (turning && s_shown > its.answerAt)
            {
                const float u = (s_shown - its.answerAt) / kWind;
                speed = u < 1.0f ? 1.0f + (kFast - 1.0f) * u * u : kFast;
            }
            const float was = its.angle;
            its.angle += dt * kDegreesASecond * speed;
            if (turning && s_shown > its.answerAt + kWind * 0.8f &&
                std::floor((was - 90.0f) / 180.0f) != std::floor((its.angle - 90.0f) / 180.0f))
                its.turnedAt = s_shown;
        }

        // The theme's icon, its middle at cx, cy, turned `degrees`.
        void drawIcon(Frame &frame, float cx, float cy, float degrees, float alpha)
        {
            const Model *m = model(s_game);
            if (!m)
                return;
            const float across = 1.0f / frame.displayAspect;
            const ps2_icon::Icon &icon = m->icon;
            const float angle = degrees * 0.017453293f;
            const float c = std::cos(angle), s = std::sin(angle);
            // A light from the front, above and left, turning with the eye.
            const std::array<float, 3> light{-0.4f, -0.6f, -0.7f};
            auto mesh = std::make_shared<MeshData>();
            mesh->transient = true;
            std::vector<float> depth;
            for (size_t v = 0; v < icon.normals.size(); ++v)
            {
                std::array<float, 3> p = position(icon, v, s_shown);
                for (int i = 0; i < 3; ++i)
                    p[i] = (p[i] - m->centre[i]) * m->scale;
                // The card's x runs the other way to the picture's.
                p[0] = -p[0];
                const auto &n = icon.normals[v];
                const float x = p[0] * c + p[2] * s, z = -p[0] * s + p[2] * c;
                const float nx = -n[0] * c + n[2] * s, nz = n[0] * s + n[2] * c;
                const float lit = 0.55f + 0.6f * std::max(0.0f, -(nx * light[0] + n[1] * light[1] + nz * light[2]));
                Vertex out{};
                out.pos[0] = cx + x * across;
                out.pos[1] = cy + p[1];
                out.pos[2] = 1.0f;
                for (int i = 0; i < 3; ++i)
                    out.color[i] = std::min(1.0f, icon.colors[v][i] / 128.0f * lit);
                out.color[3] = alpha;
                out.uv[0] = icon.uvs[v][0];
                out.uv[1] = icon.uvs[v][1];
                mesh->verts.push_back(out);
                depth.push_back(z);
            }
            // No depth test over the scene: its triangles far to near.
            std::vector<uint16_t> order(mesh->verts.size() / 3u);
            std::iota(order.begin(), order.end(), uint16_t{0});
            std::sort(order.begin(), order.end(), [&](uint16_t a, uint16_t b)
                      {
                          return depth[a * 3u] + depth[a * 3u + 1u] + depth[a * 3u + 2u] <
                                 depth[b * 3u] + depth[b * 3u + 1u] + depth[b * 3u + 2u];
                      });
            for (const uint16_t t : order)
                for (uint16_t i = 0; i < 3u; ++i)
                    mesh->indices.push_back(static_cast<uint16_t>(t * 3u + i));
            drawOver(frame, mesh, m->texture, ::milo::mat::kBlendSrcAlpha);
        }

        // Installed after native_rnd's, so it runs before the frame is
        // published: over everything else drawn. Every screen change zeroes
        // the UI clock, so it counts by the frame's step, not from a start.
        struct EndTag;
        void draw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const float now = uiSeconds(rdram);
            const float step = now >= s_lastNow ? now - s_lastNow : 0.0f;
            s_lastNow = now;
            if (s_shown < 0.0f)
                return;
            const float dt = std::fmin(step, 0.1f);
            s_shown += dt;
            bool holding = false;
            std::vector<Turning *> up; // the icons showing, left to right
            for (Turning &its : s_seats)
            {
                if (its.waiting && s_shown - its.waitAt > kMostWait)
                    boardAnswer(false, static_cast<int>(&its - s_seats.data()));
                spin(its, dt);
                holding |= its.waiting || (its.answered() && (its.turnedAt < 0.0f || s_shown < its.turnedAt + kHold));
                if (its.waiting || its.answered())
                    up.push_back(&its);
            }
            if (up.empty())
                up.push_back(&s_seats[0]);
            if (!s_busy && !holding && s_doneAt < 0.0f && s_shown >= s_startAt + kLeast - kFade)
                s_doneAt = s_shown;
            if (s_doneAt >= 0.0f && s_shown >= s_doneAt + kFade)
            {
                s_shown = s_doneAt = -1.0f;
                s_seats.fill({});
                return;
            }
            const float alpha = std::clamp(std::min(s_shown / kFade, s_doneAt >= 0.0f ? 1.0f - (s_shown - s_doneAt) / kFade : 1.0f),
                                           0.0f, 1.0f);
            Frame &frame = building();
            // Clip space: x and y from -1 to 1 across the picture, y down as
            // the icon's; a unit across is the aspect narrower than one tall.
            const float across = 1.0f / frame.displayAspect, cy = 1.0f - 2.0f * kEdge - kHeight;
            float cx = 1.0f - (2.0f * kEdge + kHeight * 0.75f + kApart * static_cast<float>(up.size() - 1u)) * across;
            for (Turning *its : up)
            {
                if (its->turnedAt >= 0.0f)
                    drawBox(rdram, ctx, runtime, frame, *its, cx, cy, alpha);
                else
                    drawIcon(frame, cx, cy, its->angle, alpha);
                cx += kApart * across;
            }
        }
    }

    bool settled()
    {
        const Turning &its = s_seats[0];
        return !its.waiting && (!its.answered() || (its.turnedAt >= 0.0f && s_shown >= its.turnedAt + kLands));
    }

    void awaitBoard(const std::string &theme, int seat)
    {
        raise(theme);
        Turning &its = s_seats[static_cast<size_t>(seat)];
        its = {.angle = its.angle, .waiting = true, .waitAt = s_shown};
    }

    void dropBoards()
    {
        for (Turning &its : s_seats)
            its.waiting = false;
    }

    void boardAnswer(bool accepted, int seat)
    {
        Turning &its = s_seats[static_cast<size_t>(seat)];
        if (!std::exchange(its.waiting, false))
            return;
        its.accepted = accepted;
        // It turns a while first, so it reads as the save it waited on.
        its.answerAt = std::max(s_shown, its.waitAt + kLeastWait);
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::addCommand("ghc_save_start", start);
        EntryHook<EndTag>::install(runtime, addresses.psRndEndDrawing, draw);
        EntryHook<SaveData2Tag>::install(runtime, addresses.saveData2, onSaveData2);
    }
}
