#pragma once

#include "render/scene.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace gh2
{
    // What a copy of the whole picture is sampled as, in place of a RndTex:
    // no guest address.
    constexpr uint32_t kScreenCopyTex = 1u;

    // The camera a draw was made with, as the engine held it at the time.
    struct Camera
    {
        uint32_t id = 0;   // the RndCam's guest address, for telling cameras apart
        Matrix view{};     // RndCam +0xc0: the inverse of its world transform
        float eye[3] = {}; // its world position, which PsCam::Select uploads as qw698 (0x19c9d4)
        float nearPlane = 1.0f;
        float farPlane = 1000.0f;
        float yFov = 0.0f; // 0 is orthographic
        float zRange[2] = {0.0f, 1.0f};
        float rect[4] = {0.0f, 0.0f, 1.0f, 1.0f}; // normalized screen x, y, w, h
        // What of the screen it may draw on besides, normalized x0, y0, x1, y1:
        // the whole of it unless a draw is cut (fret_colors.cpp).
        float clip[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        // What its picture is put through, in clip space: none unless it is
        // drawn as lying on something else (fret_colors.cpp).
        Matrix warp = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        // The RndTex it draws into (RndCam +0x2ec), 0 for the screen, and
        // that texture's size, which PsCam::Select takes as the viewport
        // (0x19c4d0) and UpdateLocal as the aspect (0x1b1f7c).
        uint32_t target = 0;
        uint32_t targetWidth = 0;
        uint32_t targetHeight = 0;
    };

    // Everything the host needs to draw one guest frame. Built on the game
    // thread from guest state, handed over whole, so the render thread never
    // reads guest memory.
    struct Frame
    {
        uint64_t serial = 0;
        uint32_t width = 640;
        uint32_t height = 448;
        float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float yRatio = 0.75f; // Rnd::YRatio for the current aspect
        // What the picture is shown at. PS2 pixels are not square: the frame
        // fills a 4:3 screen, or a 16:9 one when the aspect squeezes the
        // cameras for it.
        float displayAspect = 4.0f / 3.0f;
        std::vector<Camera> cameras;
        std::vector<DrawCall> draws;
        // --timing (dev/timing.h): when it was published, and the press its
        // pad read saw, if one did.
        uint64_t publishedNs = 0, pressEventNs = 0, pressReadNs = 0;
        uint64_t clockNs = 0; // when the highway's clock was set for it, 0 with no song
        // The points asked about while it was built (Rnd::TestPoint), each
        // for an object through a camera: render/native_points.cpp.
        struct PointTest
        {
            uint32_t object = 0; // guest address
            float point[3] = {};
            uint32_t camera = 0; // index into cameras
        };
        std::vector<PointTest> tests;
        // Part of the picture copied into a texture (PsTex::CopyFromScreen),
        // as it stood before draws[before]: the texture's size, from x and y
        // in the frame's pixels.
        struct ScreenCopy
        {
            size_t before = 0;
            uint32_t tex = 0; // the RndTex, which later draws sample as a rendered texture
            int32_t x = 0;
            int32_t y = 0;
            uint32_t width = 0;
            uint32_t height = 0;
        };
        std::vector<ScreenCopy> copies;
        // Drawn with the 360's shading and post (settings' lighting), which
        // can change from one song to the next.
        bool hdLighting = false;
        // A venue drew into it. The 360's post stage is the venue's (only
        // its venues' scenes have a PostProc): a menu with a character in
        // it has none.
        bool venue = false;
        // What a song loading behind the menus will draw once it starts
        // (ui/loading.h), its meshes and materials alone: uploaded a little
        // a frame until then, and kept meanwhile. Null for none.
        std::shared_ptr<const std::vector<DrawCall>> ahead;
        // The 360's luminance map for its post stage, null for none
        // (render/look.h).
        std::shared_ptr<const TextureData> luminance;
        // The 360's depth of field for its post stage, as its shader takes it
        // (gDepthOfField): the blur of a pixel is its depth on the 360 times
        // [0] plus [1], either side of 0, held between [2] and [3]. [3] is 0
        // for none. And the camera it was worked out for (Camera::id).
        float depthOfField[4] = {};
        uint32_t focusCamera = 0;
        // The 360's character shadow maps, one a character: the camera each
        // is drawn through (index into cameras), which looks from its light.
        std::vector<uint32_t> shadows;
        // The shadow map the game is drawing casters into now, -1 for none:
        // nothing else drawn meanwhile belongs in the picture. And the one
        // the meshes now drawn are lit under. Both set by whoever makes the
        // maps (gh2x/shadows.h) and read as each mesh is drawn.
        int32_t casting = -1;
        int32_t lit = -1;
    };

    // A shadow map's side, as the 360 has it.
    constexpr uint32_t kShadowSize = 512u;
    // Shadow maps a frame; a character past them goes without.
    constexpr uint32_t kMaxShadows = 8u;
    // What a shadow map's camera has as its target in place of a RndTex, the
    // index added: no guest address.
    constexpr uint32_t kShadowTex = 0x10u;

    // Finished frames, oldest first. The game thread publishes at EndDrawing;
    // the host thread shows each once, in order. Game frames finish at uneven
    // host times, so taking only the newest at each vsync showed one in eight
    // twice and skipped the next, which the scrolling highway shows as judder.
    class FrameQueue
    {
    public:
        void publish(const Frame &frame)
        {
            {
                std::lock_guard lock(m_mutex);
                // Room for one frame of jitter and no more, so a host stall
                // leaves at most one frame of extra delay.
                if (m_frames.size() >= kDepth)
                    m_frames.pop_front();
                m_frames.push_back(frame);
                ++m_published;
            }
            m_ready.notify_one();
        }

        // Frames published so far.
        uint64_t published()
        {
            std::lock_guard lock(m_mutex);
            return m_published;
        }

        // Frames waiting to be shown.
        size_t waiting()
        {
            std::lock_guard lock(m_mutex);
            return m_frames.size();
        }

        // The next frame not yet shown, waiting up to `wait` for one. False
        // when none came: the host shows its last again.
        bool next(Frame &out, std::chrono::microseconds wait)
        {
            std::unique_lock lock(m_mutex);
            if (!m_ready.wait_for(lock, wait, [this] { return !m_frames.empty(); }))
                return false;
            out = std::move(m_frames.front());
            m_frames.pop_front();
            return true;
        }

        // The newest frame, dropping any older not yet shown, waiting up to
        // `wait` for one. False when none came.
        bool latest(Frame &out, std::chrono::microseconds wait)
        {
            std::unique_lock lock(m_mutex);
            if (!m_ready.wait_for(lock, wait, [this] { return !m_frames.empty(); }))
                return false;
            out = std::move(m_frames.back());
            m_frames.clear();
            return true;
        }

    private:
        static constexpr size_t kDepth = 2;
        std::mutex m_mutex;
        std::condition_variable m_ready;
        std::deque<Frame> m_frames;
        uint64_t m_published = 0;
    };

    FrameQueue &frames();

    // The frame the game thread is building between BeginDrawing and
    // EndDrawing. Game thread only.
    Frame &building();

    // The frame built before it. Game thread only.
    Frame &previous();

    // What each frame from its BeginDrawing on has as Frame::ahead. Game
    // thread only.
    std::shared_ptr<const std::vector<DrawCall>> &ahead();

    // The renderer's word back on Frame::ahead: how many of that list's
    // draws it has yet to upload, as of the last frame that carried it.
    // Any thread.
    void aheadSeen(const std::vector<DrawCall> *list, size_t left);
    // How many of `list`'s draws are still to upload: SIZE_MAX until a frame
    // carrying it has been drawn. Any thread.
    size_t aheadLeft(const std::vector<DrawCall> *list);
    // The most meshes and textures a frame that drew a venue has uploaded
    // (exchanged for 0 to start again). Any thread.
    std::atomic<uint32_t> &mostMade();

    // `camera`'s index in the building frame; consecutive draws through the
    // same camera share one.
    uint32_t internCamera(const Camera &camera);
}
