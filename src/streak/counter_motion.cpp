#include "streak/counter_motion.h"

#include "guest.h"
#include "milo/layout.h"
#include "ps2_runtime.h"
#include "render/mesh_capture.h"
#include "runtime/host_clock.h"

#include <algorithm>

namespace gh2::streak_counter
{
    namespace
    {
        // Seconds for the whole way: out unhurried, back in a little quicker.
        constexpr float kOut = 0.5f, kIn = 0.45f;
        // A turn's seconds, and how far below its place, in the display's
        // space, a new digit starts: as GH3's, and still inside its wheel.
        // The ones turn with every note, which a run plays faster than a
        // whole turn, so theirs is quicker, else they never come all the way.
        // A digit starts half there: from nothing, a turn's first frame is a
        // blank wheel, one for every note in a run.
        constexpr float kTurn = 0.1f, kOnesTurn = 0.04f, kRise = 5.0f, kFrom = 0.5f;

        // Its Mat's colour's alpha, which the draw reads (native_mat.cpp).
        void fade(uint8_t *rdram, uint32_t mat, float alpha)
        {
            store<float>(rdram, mat + ::milo::mat::kColor + 12u, alpha);
        }

        // A wheel a frame into its turn: its Mat's alpha and its mesh's
        // height, linear in and rising to rest slowing.
        void turn(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const Addresses &addresses,
                  Counter::Wheel &wheel, float dt)
        {
            if (!wheel.turning || !wheel.mat || !wheel.mesh)
                return;
            const float t = wheel.along = std::min(1.0f, wheel.along + dt / wheel.length), left = 1.0f - t;
            fade(rdram, wheel.mat, kFrom + (1.0f - kFrom) * t);
            const uint32_t transform = wheel.mesh + ::milo::mesh::kTransform;
            const uint32_t z = transform + kLocalPos + 8u;
            if (std::isnan(wheel.rest))
                wheel.rest = load<float>(rdram, z);
            store<float>(rdram, z, wheel.rest - kRise * left * left);
            runtime->callGuestFunction(rdram, ctx, addresses.setDirty, {transform});
            wheel.turning = t < 1.0f;
        }
    }

    void turnTo(uint8_t *rdram, Counter::Wheel &wheel, uint32_t mat, uint32_t mesh, bool atOnce, bool ones)
    {
        wheel.mat = mat;
        wheel.mesh = mesh;
        wheel.length = ones ? kOnesTurn : kTurn;
        // There at once is a turn already done, which the next frame
        // settles: back to rest, should one have been under way.
        wheel.along = atOnce ? 1.0f : 0.0f;
        wheel.turning = true;
        fade(rdram, mat, kFrom + (1.0f - kFrom) * wheel.along);
    }

    void tint(uint8_t *rdram, Counter &counter)
    {
        // The run's colour a fraction `t` of the way across the counter, the
        // flame at 0 and the ones at 1: white with no run, gold the crown's,
        // the pearl cyan-blue to periwinkle, the rainbow a sunset, gold to blue.
        constexpr float kGold[3] = {1.0f, 0.8f, 0.25f}, kBlue[3] = {0.3f, 0.85f, 1.0f}, kPeriwinkle[3] = {0.55f, 0.55f, 1.0f};
        const auto colourAt = [&](float t, float (&colour)[3])
        {
            std::fill(colour, colour + 3, 1.0f);
            if (counter.run == 1)
                std::copy(kGold, kGold + 3, colour);
            else if (counter.run == 2)
                for (int ch = 0; ch < 3; ++ch)
                    colour[ch] = kBlue[ch] + (kPeriwinkle[ch] - kBlue[ch]) * t;
            else if (counter.run == 3)
            {
                // Sunset: gold, orange, pink, violet, blue, blended in RGB.
                static constexpr float kStops[5][3] = {
                    {1, 0.9f, 0.3f}, {1, 0.55f, 0.2f}, {1, 0.35f, 0.6f}, {0.7f, 0.4f, 1}, {0.4f, 0.6f, 1}};
                const float at = std::clamp(t, 0.0f, 1.0f) * 4.0f;
                const int k = std::min(static_cast<int>(at), 3);
                for (int ch = 0; ch < 3; ++ch)
                    colour[ch] = kStops[k][ch] + (kStops[k + 1][ch] - kStops[k][ch]) * (at - static_cast<float>(k));
            }
        };
        // With a run, the digit Mats take their colour from the vertices
        // (prelit) and the flame is the run's own picture.
        if (counter.tinted != counter.run && counter.icon && counter.iconTex[counter.run])
        {
            store<uint32_t>(rdram, counter.icon + ::milo::mat::kDiffuseTex, counter.iconTex[counter.run]);
            for (const auto &wheel : counter.digits)
                for (const uint32_t mat : wheel)
                    if (mat)
                        store<uint32_t>(rdram, mat + ::milo::mat::kPrelit, counter.run ? 1u : 0u);
            counter.tinted = counter.run;
        }
        // Each wheel's quad takes its stretch of the gradient in its
        // vertices, its left edge where the last one's right edge ended, so
        // it runs through every digit and on into the next.
        for (size_t w = 0; w < kWheels; ++w)
        {
            Counter::Wheel &wheel = counter.wheels[w];
            if (!wheel.mesh || wheel.painted == counter.run)
                continue;
            // The game holds no verts for it, only the render capture does.
            const auto geometry = capturedMesh(rdram, wheel.mesh);
            if (!geometry || geometry->verts.empty())
                continue;
            float left = INFINITY, right = -INFINITY;
            for (const Vertex &v : geometry->verts)
            {
                left = std::min(left, v.pos[0]);
                right = std::max(right, v.pos[0]);
            }
            changeCapturedVerts(wheel.mesh,
                                [&](Vertex &v)
                                {
                                    float colour[3];
                                    // The digits are wheels 1 to 3: red through violet across them.
                                    colourAt(std::max(0.0f, static_cast<float>(w) - 1.0f +
                                                                (right > left ? (v.pos[0] - left) / (right - left) : 0.0f)) /
                                                 (kWheels - 1),
                                             colour);
                                    std::copy(colour, colour + 3, v.color);
                                });
            wheel.painted = counter.run;
        }
    }

    void step(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const Addresses &addresses, uint32_t display,
              Counter &counter)
    {
        tint(rdram, counter);
        const auto now = ps2x::host_clock::now();
        const float dt = counter.last == std::chrono::steady_clock::time_point{}
                             ? 0.0f
                             : std::min(0.1f, std::chrono::duration<float>(now - counter.last).count());
        counter.last = now;
        counter.out = counter.shown ? std::min(1.0f, counter.out + dt / kOut) : std::max(0.0f, counter.out - dt / kIn);
        if (counter.shown)
            counter.showing = counter.streak;
        for (Counter::Wheel &wheel : counter.wheels)
            turn(rdram, ctx, runtime, addresses, wheel, dt);
        if (!counter.placed)
            return;
        const float in = 1.0f - counter.out, eased = 1.0f - in * in * in;
        const float place[3] = {counter.at[0], counter.at[1], counter.at[2] - counter.drop * (1.0f - eased)};
        const uint32_t pos = display + kDisplayTrans + kLocalPos;
        if (load<float>(rdram, pos) == place[0] && load<float>(rdram, pos + 4u) == place[1] &&
            load<float>(rdram, pos + 8u) == place[2])
            return;
        for (uint32_t axis = 0; axis < 3u; ++axis)
            store<float>(rdram, pos + 4u * axis, place[axis]);
        runtime->callGuestFunction(rdram, ctx, addresses.setDirty, {display + kDisplayTrans});
    }
}
