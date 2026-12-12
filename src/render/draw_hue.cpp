#include "render/draw_hue.h"

#include "render/hsv.h"
#include "render/recolored.h"

#include <cmath>
#include <tuple>

namespace gh2
{
    namespace
    {
        float s_hue = 0.0f, s_saturation = 1.0f, s_value = 1.0f, s_across = 1.0f, s_up = 1.0f;
        // Warm hues, in sixths of the wheel: from magenta-red round to
        // yellow-green.
        constexpr float kWarmFrom = 5.5f, kWarmUpTo = 1.4f;

        void turn(float *rgb, float degrees)
        {
            const Hsv hsv = toHsv(rgb);
            // Fire's colours alone, red to yellow and a little either side.
            if (hsv.s == 0.0f || (hsv.sixths > kWarmUpTo && hsv.sixths < kWarmFrom))
                return;
            fromHsv(std::fmod(hsv.sixths + degrees / 60.0f + 12.0f, 6.0f), hsv.s * s_saturation, hsv.v * s_value, rgb);
        }

        // Each texture turned once for each hue it is drawn at.
        Recolored<std::tuple<float, float, float>> s_turned;
    }

    void setDrawHue(float degrees, float saturation, float value)
    {
        s_hue = degrees;
        s_saturation = saturation;
        s_value = value;
    }
    void turnColor(float *rgb)
    {
        if (s_hue != 0.0f)
            turn(rgb, s_hue);
    }

    void turnMaterial(Material &material)
    {
        if (s_hue == 0.0f)
            return;
        turn(material.color, s_hue);
        if (material.texture)
            material.texture = s_turned(material.texture, {s_hue, s_saturation, s_value},
                                        [](float *rgb) { turn(rgb, s_hue); });
    }

    void setSpriteStretch(float across, float up)
    {
        s_across = across;
        s_up = up;
    }
    float spriteAcross() { return s_across; }
    float spriteUp() { return s_up; }
}
