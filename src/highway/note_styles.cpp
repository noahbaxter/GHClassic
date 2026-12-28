#include "highway/note_styles.h"

#include "content/campaigns.h"
#include "disc/ark.h"
#include "gameplay/engine/note_engine.h"
#include "gh1/career.h"
#include "highway/fret_colors.h"
#include "highway/gem_looks.h"
#include "milo/layout.h"
#include "milo/milo.h"
#include "render/hsv.h"
#include "render/recolored.h"
#include "render/texture_store.h"
#include "save/profiles.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <functional>
#include <map>
#include <tuple>

namespace gh2
{
    namespace
    {
        constexpr const char *kPref = "note_style";
        constexpr std::string_view kStyleNames[kNoteStyles] = {"venue", "engine", "gh2", "gh1", "flat", "eyeball", "wire"};
        constexpr float kWireHalf = 0.006f;     // a bar's half width, of the mesh's size
        constexpr float kWireTailHalf = 0.025f; // a sustain's, in track units: it has no fixed size
        constexpr float kFlatSaturation = 0.88f, kFlatValue = 0.95f;
        using palette::kBlack, palette::kRed, palette::kStock, palette::kWhite;

        // Whether a style's art isn't the art the highway loaded with.
        bool swapsArt(int style)
        {
            return (style == kNoteGh1 && !campaigns::gh1Highway()) || (style == kNoteGh2 && campaigns::gh1Highway());
        }

        // A gem's body, of any kind, as Flat draws it: not its cap.
        bool gemBody(std::string_view name)
        {
            const auto has = [&](std::string_view part) { return name.find(part) != std::string_view::npos; };
            return (has("gem") || has("_bonus")) && !has("smash") && !has("spark") && !has("bonustop") && !has("glow");
        }

        // A color at full strength, for a pass drawn unlit: the rings' pale
        // inks and the venue's light would wash it out.
        void pureColor(int color, float *rgb)
        {
            if (color == kStock)
                std::copy(kStarPowerCyan, kStarPowerCyan + 3, rgb);
            else if (color == kWhite || color == kBlack)
                rgb[0] = rgb[1] = rgb[2] = color == kWhite ? 0.95f : 0.08f;
            else
                fromHsv(colorLook(color).hue / 60.0f, kFlatSaturation, kFlatValue * colorLook(color).value, rgb);
        }

        // The eyeball art for a lane's color. It paints every lane's cell the
        // same, so its red veins take the color, and its green iris, on a cap
        // all lanes share, goes grey.
        std::shared_ptr<const TextureData> eyeballArt(int color)
        {
            static const std::shared_ptr<const TextureData> s_from = []() -> std::shared_ptr<const TextureData>
            {
                const auto file = ark::readOwn(0u, "track/gen/track.milo_ps2");
                const auto scene = file ? milo::read(*file) : std::nullopt;
                const auto at = scene ? milo::find(*scene, "gem_eyeball.tex") : std::nullopt;
                return at ? textures::decodeTex(scene->bodies[*at], scene->version, true) : nullptr;
            }();
            static Recolored<int> s_painted;
            if (!s_from)
                return nullptr;
            return s_painted(s_from, color,
                             [&](float *rgb)
                             {
                                 const Hsv hsv = toHsv(rgb);
                                 if (tintOf(rgb) == Tint::kGrey)
                                     return;
                                 if (hsv.sixths > 1.0f && hsv.sixths < 3.0f)
                                     rgb[0] = rgb[1] = rgb[2] = hsv.v;
                                 else if (color == kWhite || color == kBlack)
                                     rgb[0] = rgb[1] = rgb[2] = color == kWhite ? hsv.v : hsv.v * 0.25f;
                                 else
                                     // Pushed well past the art's: pale veins all read alike.
                                     fromHsv(colorLook(color).hue / 60.0f, std::min(1.0f, hsv.s * 1.8f + 0.2f),
                                             hsv.v * colorLook(color).value, rgb);
                             });
        }

        // A mesh's edges as thin solid bars, each two crossed quads so it
        // has width from any camera: Metal has no wide lines. Verts that
        // share a place are one corner, so UV seams don't double an edge.
        // Each corner's color is `paint`'s for the vertex that first puts it.
        std::shared_ptr<MeshData> buildWire(const MeshData *from, const std::function<void(const Vertex &, float *)> &paint,
                                            float fixedHalf)
        {
            using V3 = std::array<float, 3>;
            const auto sub = [](const V3 &a, const V3 &b) { return V3{a[0] - b[0], a[1] - b[1], a[2] - b[2]}; };
            const auto dot = [](const V3 &a, const V3 &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
            const auto cross = [](const V3 &a, const V3 &b)
            { return V3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; };
            const auto unit = [&](const V3 &a)
            {
                const float length = std::sqrt(dot(a, a));
                return length > 1e-6f ? V3{a[0] / length, a[1] / length, a[2] / length} : V3{0.0f, 0.0f, 0.0f};
            };

            V3 low{FLT_MAX, FLT_MAX, FLT_MAX}, high{-FLT_MAX, -FLT_MAX, -FLT_MAX};
            for (const Vertex &v : from->verts)
                for (size_t c = 0; c < 3; ++c)
                {
                    low[c] = std::min(low[c], v.pos[c]);
                    high[c] = std::max(high[c], v.pos[c]);
                }
            // Lines as wide by a gem's middle extent, so an open's long bar
            // is as fine as a gem.
            V3 extents{high[0] - low[0], high[1] - low[1], high[2] - low[2]};
            const float size = std::max({extents[0], extents[1], extents[2], 1e-3f});
            std::sort(extents.begin(), extents.end());
            const float half = fixedHalf > 0.0f ? fixedHalf : std::max(extents[1], 1e-3f) * kWireHalf;

            std::map<std::array<long, 3>, uint32_t> corners;
            std::vector<V3> places, colors;
            const auto corner = [&](uint16_t index)
            {
                const V3 p{from->verts[index].pos[0], from->verts[index].pos[1], from->verts[index].pos[2]};
                const std::array<long, 3> key{std::lround(p[0] / size * 1000.0f), std::lround(p[1] / size * 1000.0f),
                                              std::lround(p[2] / size * 1000.0f)};
                const auto [at, added] = corners.try_emplace(key, static_cast<uint32_t>(places.size()));
                if (added)
                {
                    places.push_back(p);
                    paint(from->verts[index], colors.emplace_back().data());
                }
                return at->second;
            };
            std::map<std::pair<uint32_t, uint32_t>, V3> edges; // each with its faces' normals summed
            for (size_t i = 0; i + 2u < from->indices.size(); i += 3u)
            {
                // The flat shadow under a gem, on the atlas's first cell.
                if (std::all_of(from->indices.begin() + static_cast<std::ptrdiff_t>(i),
                                from->indices.begin() + static_cast<std::ptrdiff_t>(i + 3u), [&](uint16_t index)
                                { return from->verts[index].uv[0] < 0.25f && from->verts[index].uv[1] < 0.5f; }))
                    continue;
                const uint32_t t[3] = {corner(from->indices[i]), corner(from->indices[i + 1]), corner(from->indices[i + 2])};
                if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2])
                    continue;
                const V3 face = unit(cross(sub(places[t[1]], places[t[0]]), sub(places[t[2]], places[t[0]])));
                for (int e = 0; e < 3; ++e)
                {
                    V3 &sum = edges[std::minmax(t[e], t[(e + 1) % 3])];
                    for (size_t c = 0; c < 3; ++c)
                        sum[c] += face[c];
                }
            }

            auto to = std::make_shared<MeshData>();
            const auto put = [&](const V3 &p, const V3 &n, const V3 &rgb)
            {
                Vertex v{};
                std::copy(p.begin(), p.end(), v.pos);
                std::copy(n.begin(), n.end(), v.normal);
                std::copy(rgb.begin(), rgb.end(), v.color);
                v.color[3] = 1.0f;
                to->verts.push_back(v);
            };
            const auto bar = [&](uint32_t from, uint32_t till, const V3 &across, const V3 &n)
            {
                const V3 &a = places[from], &b = places[till];
                const auto base = static_cast<uint16_t>(to->verts.size());
                const V3 off{across[0] * half, across[1] * half, across[2] * half};
                put(sub(a, off), n, colors[from]);
                put(V3{a[0] + off[0], a[1] + off[1], a[2] + off[2]}, n, colors[from]);
                put(sub(b, off), n, colors[till]);
                put(V3{b[0] + off[0], b[1] + off[1], b[2] + off[2]}, n, colors[till]);
                for (const int k : {0, 1, 2, 2, 1, 3})
                    to->indices.push_back(static_cast<uint16_t>(base + k));
            };
            for (const auto &[edge, sum] : edges)
            {
                if (to->verts.size() + 8u > 0xffffu)
                    break;
                // The art's black (a strum's ring under its cap) is left out,
                // so its cap reads flat, against a HOPO's raised color.
                const auto dark = [&](uint32_t at) { return *std::max_element(colors[at].begin(), colors[at].end()) < 0.15f; };
                if (dark(edge.first) && dark(edge.second))
                    continue;
                const V3 &a = places[edge.first], &b = places[edge.second];
                const V3 along = unit(sub(b, a));
                V3 normal = unit(sub(sum, V3{along[0] * dot(sum, along), along[1] * dot(sum, along), along[2] * dot(sum, along)}));
                if (dot(normal, normal) == 0.0f)
                    normal = unit(cross(along, std::fabs(along[1]) < 0.9f ? V3{0.0f, 1.0f, 0.0f} : V3{1.0f, 0.0f, 0.0f}));
                bar(edge.first, edge.second, unit(cross(along, normal)), normal);
                bar(edge.first, edge.second, normal, normal);
            }
            return to;
        }

        // A gem's wire in its own art's colors: its texture where its
        // vertices sit, the colored parts turned to `color` (kStock for
        // none). Built once for each mesh, art and color.
        std::shared_ptr<const MeshData> wireMesh(const std::shared_ptr<const MeshData> &from,
                                                 const std::shared_ptr<const TextureData> &art, int color)
        {
            struct Wire
            {
                std::shared_ptr<const MeshData> from;
                std::shared_ptr<const TextureData> art;
                std::shared_ptr<const MeshData> to;
            };
            static std::map<std::tuple<const MeshData *, const TextureData *, int>, Wire> s_wires;
            Wire &found = s_wires[{from.get(), art.get(), color}];
            if (found.from == from && found.art == art)
                return found.to;
            std::erase_if(s_wires, [&](const auto &entry)
                          { return &entry.second != &found && entry.second.from.use_count() == 1; });
            const auto paint = [&](const Vertex &v, float *rgb)
            {
                // No art: a tap, whose glass is too pale to read as lines,
                // drawn in its color at full strength.
                if (!art && color != kStock)
                    return pureColor(color, rgb);
                std::fill(rgb, rgb + 3, 1.0f);
                if (art && art->width && art->height && !art->rgba.empty())
                {
                    const auto texel = [](float uv, uint32_t size)
                    {
                        const float wrapped = uv - std::floor(uv);
                        return std::min(static_cast<uint32_t>(wrapped * static_cast<float>(size)), size - 1u);
                    };
                    const size_t at = (static_cast<size_t>(texel(v.uv[1], art->height)) * art->width + texel(v.uv[0], art->width)) * 4u;
                    for (int c = 0; c < 3; ++c)
                        rgb[c] *= art->rgba[at + static_cast<size_t>(c)] / 255.0f;
                }
                if (color != kStock)
                    liftToColor(rgb, color);
            };
            found = {from, art, buildWire(from.get(), paint, 0.0f)};
            return found.to;
        }

        // A pass drawn as its vertices' colors alone: unlit, untextured.
        void unlit(DrawCall &draw)
        {
            draw.material.texture = nullptr;
            draw.material.prelit = true;
            draw.material.useEnviron = false;
        }

        void wirePass(DrawCall &draw)
        {
            unlit(draw);
            draw.material.blend = ::milo::mat::kBlendSrc;
            draw.material.zMode = ::milo::mat::kZNormal;
            draw.material.texGen = ::milo::mat::kTexGenNone;
            std::fill(draw.material.color, draw.material.color + 4, 1.0f);
        }

        // A Wire sustain: its sheet's triangles as bars, rebuilt each draw
        // since a tail bends and shortens. Its glow stays: as bars it would
        // fill it in.
        bool drawWireTail(const TrackLook &look, std::string_view mat, NotePiece note, DrawCall &draw)
        {
            if (!draw.mesh || draw.mesh->verts.empty() || mat.rfind("tail_", 0u) != 0u || mat.rfind("tail_glow", 0u) == 0u)
                return false;
            // An open's and star power's colors are in its vertices.
            const Tint tint = tintOf(draw.mesh->verts.front().color);
            int color = note ? look.colors.of(note) : kWhite;
            if (mat == "tail_bonus.mat" || tint == Tint::kStar)
                color = look.colors.starPower;
            else if (tint == Tint::kOpen)
                color = look.colors.opens[0];
            float rgb[3] = {0.35f, 0.35f, 0.35f}; // a missed one
            if (mat != "tail_miss.mat")
                pureColor(color, rgb);
            auto wire = buildWire(draw.mesh.get(), [&](const Vertex &, float *to) { std::copy(rgb, rgb + 3, to); }, kWireTailHalf);
            wire->transient = true;
            draw.mesh = std::move(wire);
            wirePass(draw);
            return true;
        }

        // A Wire note: its body and star as bars in its color, or star
        // power's under it, its cap white and a HOPO's top its color.
        bool drawWire(const TrackLook &look, std::string_view mesh, std::string_view mat, NotePiece note, DrawCall &draw)
        {
            if (!draw.mesh || mesh.find("shadow") != std::string_view::npos)
                return false;
            static constexpr std::string_view kWireMats[] = {"gem.mat",      "top.mat",       "star.mat",     "star2.mat",
                                                             "gem2.mat",     "gem_bonus.mat", "open_gem.mat", "open_cap.mat",
                                                             "open_top.mat", "open_tap.mat",  "star_base.mat"};
            // A tap's body, cap and a phrase's star pieces: tap_<lane>_gem.mat,
            // tap_<lane>_cap.mat, tap_<lane>_star.mat, tap_<lane>_top_star.mat,
            // tap_star_base.mat.
            const bool tap = mat.rfind("tap_", 0u) == 0u &&
                             (mat.ends_with("_gem.mat") || mat.ends_with("_cap.mat") || mat.ends_with("_star.mat") ||
                              mat.ends_with("star_base.mat"));
            if (!tap && std::find(std::begin(kWireMats), std::end(kWireMats), mat) == std::end(kWireMats))
                return false;
            const bool star = mesh.find("bonus") != std::string_view::npos || mat == "gem_bonus.mat";
            const int color = star ? look.colors.starPower : note ? look.colors.of(note) : kStock;
            draw.mesh = wireMesh(draw.mesh, tap ? nullptr : draw.material.texture, color);
            wirePass(draw);
            return true;
        }

        // A Flat gem: one solid color, no art and no shading.
        bool drawFlat(const TrackLook &look, std::string_view mesh, NotePiece note, DrawCall &draw)
        {
            if (!gemBody(mesh))
                return false;
            const bool star = mesh.find("bonus") != std::string_view::npos;
            if (!star && !note)
                return false;
            float rgb[3];
            pureColor(star ? look.colors.starPower : look.colors.of(note), rgb);
            unlit(draw);
            // A prelit pass takes its color from its vertices.
            draw.material.color[0] = draw.material.color[1] = draw.material.color[2] = 1.0f;
            if (draw.mesh)
            {
                auto copy = std::make_shared<MeshData>(*draw.mesh);
                for (Vertex &v : copy->verts)
                    std::copy(rgb, rgb + 3, v.color);
                draw.mesh = std::move(copy);
            }
            return true;
        }

        // An Eyeball gem: its body and cap on the eyeball art in its lane's
        // color, its star pieces as ever.
        bool drawEyeball(const TrackLook &look, std::string_view mesh, std::string_view mat, NotePiece note, DrawCall &draw)
        {
            if ((mat != "gem.mat" && mat != "top.mat") || mesh.find("star") != std::string_view::npos)
                return false;
            if (auto art = eyeballArt(note ? look.colors.of(note) : kRed))
                draw.material.texture = std::move(art);
            return true;
        }

        // Whether taps are drawn flat, as GH1's gems are: on GH1's highway,
        // its gems its own.
        bool flatTaps(int style)
        {
            return campaigns::gh1Highway() && (style == kNoteVenue || style == kNoteGh1);
        }

        // A lane's tap (highway/extended/guitar/tap_pieces.h, made from GH2's
        // shaded gem.tex) in GH1's flat color for the lane: its body on GH1's
        // gem.tex, one even shade, its lip and its cap's top and ring the
        // color, the cap's base left white.
        void flattenTap(std::string_view mat, NotePiece note, DrawCall &draw)
        {
            const bool body = mat.ends_with("_gem.mat");
            if (note.kind != NotePiece::kFret || mat.rfind("tap_", 0u) != 0u || (!body && !mat.ends_with("_cap.mat")))
                return;
            const auto art = gh1::highwayGemArt(true);
            if (!art || art->rgba.empty() || !draw.material.texture)
                return;
            // The cap is drawn at twice its texture and unlit: as bright as a
            // lit gem at this.
            constexpr float kCap = 0.6f, kPale = 0.25f;
            // gem.tex is 4 by 2 cells, the lanes' from its third on.
            const uint32_t cell = 2u + static_cast<uint32_t>(note.index);
            const uint32_t x = (cell % 4u * 2u + 1u) * art->width / 8u, y = (cell / 4u * 2u + 1u) * art->height / 4u;
            const uint8_t *texel = &art->rgba[(static_cast<size_t>(y) * art->width + x) * 4u];
            const float lane[3] = {texel[0] / 255.0f, texel[1] / 255.0f, texel[2] / 255.0f};
            const auto paint = [&](float *rgb, float shade)
            {
                for (int c = 0; c < 3; ++c)
                    rgb[c] = std::min(1.0f, lane[c] * shade);
            };
            static Recolored<int> s_bodies, s_caps;
            if (body)
                draw.material.texture = s_bodies(art, note.index,
                                                 [&](float *rgb)
                                                 {
                                                     if (toHsv(rgb).v > 0.0f)
                                                         paint(rgb, 1.0f);
                                                 });
            else
                draw.material.texture = s_caps(draw.material.texture, note.index,
                                               [&](float *rgb)
                                               {
                                                   if (toHsv(rgb).s >= kPale)
                                                       paint(rgb, kCap);
                                               });
        }
    }

    int seatNoteStyle(int seat)
    {
        const auto kept = save::seatPrefText(seat, kPref);
        for (int s = 0; kept && s < kNoteStyles; ++s)
            if (kStyleNames[s] == *kept)
                return s == kNoteGh1 && !hasGh1Gems() ? kNoteVenue : s;
        return kNoteVenue;
    }

    void keepSeatNoteStyle(int seat, int style)
    {
        if (style >= 0 && style < kNoteStyles)
            save::keepSeatPrefText(seat, kPref, std::string(kStyleNames[style]));
    }

    bool hasGh1Gems()
    {
        return gh1::highwayGemArt(true) != nullptr;
    }

    int drawnNoteStyle(int seat)
    {
        const int style = seatNoteStyle(seat);
        if (style != kNoteEngine)
            return style;
        return noteEngine() == NoteEngine::kGh1 && hasGh1Gems() ? kNoteGh1 : kNoteGh2;
    }

    bool restyles(int style)
    {
        return style == kNoteFlat || style == kNoteEyeball || style == kNoteWire || swapsArt(style) || flatTaps(style);
    }

    bool drawStyled(const TrackLook &look, std::string_view mesh, std::string_view mat, NotePiece meshOf,
                    NotePiece matOf, DrawCall &draw)
    {
        switch (look.style)
        {
        case kNoteWire: return drawWire(look, mesh, mat, meshOf, draw) || drawWireTail(look, mat, matOf, draw);
        case kNoteFlat: return drawFlat(look, mesh, meshOf, draw);
        case kNoteEyeball: return drawEyeball(look, mesh, mat, meshOf, draw);
        default:
            // Another game's gem art than the highway loaded with.
            if (swapsArt(look.style) && mat == "gem.mat")
                if (auto art = gh1::highwayGemArt(look.style == kNoteGh1))
                    draw.material.texture = std::move(art);
            if (flatTaps(look.style))
                flattenTap(mat, matOf, draw);
            return false;
        }
    }
}
