#include "highway/preview_frame.h"

#include "guest.h"
#include "highway/gem_looks.h"
#include "hook.h"
#include "milo/layout.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace gh2
{
    namespace
    {
        const Addresses *s_addresses = nullptr;

        bool s_on = false;
        // The preview's track camera (Track +0xa4), and how it is framed.
        uint32_t s_trackCam = 0u;
        float s_frameScale = 1.0f, s_frameAt[2] = {0.5f, 0.5f}, s_frameBottom = 1.0f;
        // The preview's meter: scale, about x, y, then moved dx, dy.
        std::array<float, 5> s_meterFrame = {1.0f, 0.5f, 0.5f, 0.0f, 0.0f};
        // The menu's lit lanes (previewLitLanes): the Mesh they hang from
        // and the meshes drawn, as Hmx::Objects, and the track's group they
        // were last put in.
        uint32_t s_litRoot = 0u, s_litIn = 0u;
        std::vector<uint32_t> s_litMeshes;

        // The menus' camera, which turns as a screen comes and goes
        // (ui/transitions.h), and what it makes of its plane at rest.
        constexpr std::string_view kMenuCam = "meta.cam";
        uint32_t s_menuCam = 0u;
        // A 3 by 3 in rows, taking (x, y, w) in clip space.
        using Flat = std::array<double, 9>;
        std::optional<Flat> s_menuRest;

        Flat times(const Flat &a, const Flat &b)
        {
            Flat out{};
            for (size_t row = 0; row < 3; ++row)
                for (size_t col = 0; col < 3; ++col)
                    for (size_t k = 0; k < 3; ++k)
                        out[row * 3 + col] += a[row * 3 + k] * b[k * 3 + col];
            return out;
        }

        std::optional<Flat> inverse(const Flat &m)
        {
            const Flat adjugate = {m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                                   m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                                   m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
            const double det = m[0] * adjugate[0] + m[1] * adjugate[3] + m[2] * adjugate[6];
            if (std::abs(det) < 1e-12)
                return std::nullopt;
            Flat out = adjugate;
            for (double &v : out)
                v /= det;
            return out;
        }

        // Where the menus' plane (y 0, its posters and rows) is on the screen
        // now: (x, z, 1) on it to clip space's (x, y, w).
        std::optional<Flat> menuPlane(uint8_t *rdram)
        {
            if (s_menuCam == 0u)
                return std::nullopt;
            const auto at = [&](uint32_t row, uint32_t col)
            { return static_cast<double>(load<float>(rdram, s_menuCam + ::milo::transformable::kLocal + row * 16u + col * 4u)); };
            const double xScale = load<float>(rdram, s_menuCam + ::milo::camera::kXScale);
            const double yScale = load<float>(rdram, s_menuCam + ::milo::camera::kYScale);
            Flat out{};
            for (size_t i = 0; i < 3; ++i)
            {
                // The plane's x, its z and its middle in the camera's space:
                // its axes are its rows.
                const double p[3] = {i == 0 ? 1.0 : 0.0, 0.0, i == 1 ? 1.0 : 0.0};
                double in[3] = {};
                for (uint32_t axis = 0; axis < 3; ++axis)
                    for (uint32_t k = 0; k < 3; ++k)
                        in[axis] += (p[k] - (i == 2 ? at(3, k) : 0.0)) * at(axis, k);
                out[i * 3] = in[0] * xScale;
                out[i * 3 + 1] = in[2] * yScale;
                out[i * 3 + 2] = in[1];
            }
            return out;
        }

        // Its camera's picture put in the rect `to` (normalized), cut off at
        // `bottom`, and carried as the menus' camera has carried their plane
        // from rest, so it turns in and out with the poster it is on.
        void stickToMenu(uint8_t *rdram, Camera &camera, const float to[4], float bottom)
        {
            Flat turn = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            const auto now = menuPlane(rdram);
            if (now && s_menuRest && *now != *s_menuRest)
                if (const auto back = inverse(*s_menuRest))
                    turn = times(*back, *now);

            // What of the screen the rect and its cut leave, carried too: the
            // box round it.
            const double x0 = std::max(to[0], 0.0f), x1 = std::min(to[0] + to[2], 1.0f);
            const double y0 = std::max(to[1], 0.0f), y1 = std::min({to[1] + to[3], bottom, 1.0f});
            double box[4] = {1.0, 1.0, 0.0, 0.0};
            double least = 1.0; // how little of its w a corner of the screen keeps
            for (const double x : {0.0, 1.0})
                for (const double y : {0.0, 1.0})
                {
                    const auto put = [&](double nx, double ny, double out[3])
                    {
                        for (size_t c = 0; c < 3; ++c)
                            out[c] = (nx * 2.0 - 1.0) * turn[c] + (ny * 2.0 - 1.0) * turn[3 + c] + turn[6 + c];
                    };
                    double corner[3];
                    put(x, y, corner);
                    least = std::min(least, corner[2]);
                    put(x == 0.0 ? x0 : x1, y == 0.0 ? y0 : y1, corner);
                    const double w = std::max(corner[2], 1e-3);
                    const double sx = corner[0] / w * 0.5 + 0.5, sy = corner[1] / w * 0.5 + 0.5;
                    box[0] = std::min(box[0], sx);
                    box[1] = std::min(box[1], sy);
                    box[2] = std::max(box[2], sx);
                    box[3] = std::max(box[3], sy);
                }
            for (size_t i = 0; i < 4; ++i)
                camera.clip[i] = static_cast<float>(box[i]);

            // Into the rect from the whole screen, then carried. Its own
            // rect's shape, which the projection goes by, is kept in x.
            const double shape = camera.rect[2] != 0.0f ? camera.rect[3] / camera.rect[2] : 1.0f;
            const Flat placed = {to[2] * shape, 0, 0, 0, to[3], 0, 2.0 * to[0] + to[2] - 1.0, 2.0 * to[1] + to[3] - 1.0, 1};
            const Flat all = times(placed, turn);
            // z kept in step with w, so none of it passes the near end.
            camera.warp = {static_cast<float>(all[0]), static_cast<float>(all[1]), 0, static_cast<float>(all[2]),
                           static_cast<float>(all[3]), static_cast<float>(all[4]), 0, static_cast<float>(all[5]),
                           0, 0, static_cast<float>(std::clamp(least, 0.05, 1.0)), 0,
                           static_cast<float>(all[6]), static_cast<float>(all[7]), 0, static_cast<float>(all[8])};
            camera.rect[0] = camera.rect[1] = 0.0f;
            camera.rect[2] = camera.rect[3] = 1.0f;
        }

        // Track::Track: a new track, maybe where the last was, without the
        // lit lanes till its first draw puts them in.
        struct TrackMadeTag;
        void onTrackMade(uint8_t *, R5900Context *, PS2Runtime *) { s_litIn = 0u; }
    }

    void startPreviewFrame(uint8_t *rdram, bool on)
    {
        s_on = on;
        s_trackCam = 0u;
        s_menuRest = menuPlane(rdram);
    }

    void previewTrackDrawn(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t track)
    {
        s_trackCam = load<uint32_t>(rdram, track + 0xa4u);
        // The menu's lit lanes drawn in the track's group (+0x6c) and placed
        // under its place (+0x60's RndTransformable, 0x50 in), as
        // Track::SetupLightning puts its lightning: once for each track made.
        const uint32_t group = load<uint32_t>(rdram, track + 0x6cu);
        const uint32_t place = load<uint32_t>(rdram, track + 0x60u);
        if (group == 0u || place == 0u || group == s_litIn || s_litRoot == 0u)
            return;
        s_litIn = group;
        for (const uint32_t mesh : s_litMeshes)
            runtime->callGuestFunction(rdram, ctx, s_addresses->rndGroupAddObject, {group, mesh, 0u});
        runtime->callGuestFunction(rdram, ctx, s_addresses->setTransParent,
                                   {s_litRoot - ::milo::mesh::kObjectBase + ::milo::mesh::kTransform, place + 0x50u, 0u});
    }

    void framePreviewTrack(float scale, float x, float y, float bottom)
    {
        s_frameScale = scale;
        s_frameAt[0] = x;
        s_frameAt[1] = y;
        s_frameBottom = bottom;
    }

    void framePreviewMeter(float scale, float x, float y, float dx, float dy)
    {
        s_meterFrame = {scale, x, y, dx, dy};
    }

    void framePreviewCamera(uint8_t *rdram, Camera &camera)
    {
        if (camera.id != s_menuCam && objectName(rdram, load<uint32_t>(rdram, camera.id)) == kMenuCam)
            s_menuCam = camera.id;
        if (!s_on || camera.id != s_trackCam)
            return;
        const float(&r)[4] = camera.rect;
        const float to[4] = {s_frameAt[0] + (r[0] - s_frameAt[0]) * s_frameScale,
                             s_frameAt[1] + (r[1] - s_frameAt[1]) * s_frameScale, r[2] * s_frameScale, r[3] * s_frameScale};
        stickToMenu(rdram, camera, to, s_frameBottom);
    }

    void framePreviewMeterDraw(std::string_view mesh, uint8_t *rdram, DrawCall &draw)
    {
        // A star meter mesh (star_meter.milo's amp_*) drawn by a copy of its
        // camera framed as the preview has it.
        if (!s_on || mesh.rfind("amp_", 0u) != 0u || draw.camera >= building().cameras.size())
            return;
        Camera camera = building().cameras[draw.camera];
        const auto &[scale, x, y, dx, dy] = s_meterFrame;
        const float to[4] = {x + (camera.rect[0] - x) * scale + dx, y + (camera.rect[1] - y) * scale + dy,
                             camera.rect[2] * scale, camera.rect[3] * scale};
        stickToMenu(rdram, camera, to, 1.0f);
        draw.camera = internCamera(camera);
    }

    void previewLitLanes(uint32_t root, std::vector<uint32_t> meshes)
    {
        s_litRoot = root;
        s_litMeshes = std::move(meshes);
        s_litIn = 0u;
    }

    void installPreviewFrame(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        EntryHook<TrackMadeTag>::install(runtime, addresses.trackCtor, onTrackMade);
    }
}
