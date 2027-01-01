#include "ui/judgement_labels.h"

#include "judgement_faces.h"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gh2::judgements
{
    namespace
    {
        // A label's colours, left to right.
        using Colors = std::vector<std::array<float, 3>>;
        Colors colorsOf(int label)
        {
            switch (label)
            {
            case tiers::kJudgement1: // a rainbow
                return {{255, 70, 70}, {255, 160, 40}, {255, 235, 50}, {60, 240, 100}, {60, 180, 255}, {124, 92, 255}, {255, 90, 230}};
            case tiers::kJudgement2: // pearl
                return {{32, 224, 255}, {60, 120, 255}, {140, 50, 255}, {225, 50, 255}, {32, 224, 255}};
            case tiers::kJudgement3:
                return {{0, 204, 0}};
            case tiers::kJudgement4:
                return {{0, 159, 255}};
            case tiers::kJudgement5:
                return {{235, 0, 165}};
            case tiers::kMissed:
                return {{230, 0, 0}};
            case tiers::kHeld:
                return {{245, 147, 0}};
            default: // tiers::kDropped
                return {{168, 0, 224}};
            }
        }

        constexpr float kSize = 120.0f;             // the letters' em, pixels
        constexpr int kMargin = 30;                 // round them, for the slab
        constexpr int kLine = 2, kSlab = 10;        // each grown past the letters
        constexpr float kLean = 0.25f;              // across for each up
        constexpr int kHeight = 160, kGap = 4;      // a label's on the sheet
        constexpr float kRimShade = 0.45f, kSlabShade = 0.75f, kLineShade = 0.55f; // of its colour

        // One value a pixel, 0 to 1.
        struct Plane
        {
            int w, h;
            std::vector<float> v;
            Plane(int width, int height, float value = 0.0f) : w(width), h(height), v(size_t(width) * height, value) {}
            float &at(int x, int y) { return v[size_t(y) * w + x]; }
            float get(int x, int y) const { return v[size_t(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; }
            float sample(float x, float y) const
            {
                const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
                const float fx = x - x0, fy = y - y0;
                return (get(x0, y0) * (1 - fx) + get(x0 + 1, y0) * fx) * (1 - fy) +
                       (get(x0, y0 + 1) * (1 - fx) + get(x0 + 1, y0 + 1) * fx) * fy;
            }
        };

        stbtt_fontinfo face(const unsigned char *file)
        {
            stbtt_fontinfo info;
            stbtt_InitFont(&info, file, stbtt_GetFontOffsetForIndex(file, 0));
            return info;
        }

        // `word` over what `plane` holds, both faces' letters in one place.
        void letter(Plane &plane, const stbtt_fontinfo &font, const char *word)
        {
            const float scale = stbtt_ScaleForMappingEmToPixels(&font, kSize);
            const int baseline = kMargin + int(kSize);
            int pen = kMargin;
            for (const char *c = word; *c; ++c)
            {
                int x0, y0, x1, y1, advance, bearing;
                stbtt_GetCodepointBitmapBox(&font, *c, scale, scale, &x0, &y0, &x1, &y1);
                std::vector<unsigned char> glyph(size_t(x1 - x0) * (y1 - y0));
                stbtt_MakeCodepointBitmap(&font, glyph.data(), x1 - x0, y1 - y0, x1 - x0, scale, scale, *c);
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x)
                        if (const int px = pen + x, py = baseline + y; px >= 0 && px < plane.w && py >= 0 && py < plane.h)
                            plane.at(px, py) = std::max(plane.at(px, py), glyph[size_t(y - y0) * (x1 - x0) + (x - x0)] / 255.0f);
                stbtt_GetCodepointHMetrics(&font, *c, &advance, &bearing);
                pen += int(std::lround(advance * scale));
            }
        }

        int width(const stbtt_fontinfo &font, const char *word)
        {
            const float scale = stbtt_ScaleForMappingEmToPixels(&font, kSize);
            int total = 0;
            for (const char *c = word; *c; ++c)
            {
                int advance, bearing;
                stbtt_GetCodepointHMetrics(&font, *c, &advance, &bearing);
                total += int(std::lround(advance * scale));
            }
            return total;
        }

        // Grown by `by` each way, square.
        Plane grown(const Plane &from, int by)
        {
            Plane across(from.w, from.h), out(from.w, from.h);
            for (int y = 0; y < from.h; ++y)
                for (int x = 0; x < from.w; ++x)
                    for (int d = -by; d <= by; ++d)
                        across.at(x, y) = std::max(across.at(x, y), from.get(x + d, y));
            for (int y = 0; y < from.h; ++y)
                for (int x = 0; x < from.w; ++x)
                    for (int d = -by; d <= by; ++d)
                        out.at(x, y) = std::max(out.at(x, y), across.get(x, y + d));
            return out;
        }

        void lay(Plane &shade, const Plane &shape, float value)
        {
            for (size_t i = 0; i < shade.v.size(); ++i)
                shade.v[i] += (value - shade.v[i]) * shape.v[i];
        }

        struct Label
        {
            int w = 0;
            std::vector<uint8_t> rgba;
        };

        Label draw(const char *word, const Colors &colors, const stbtt_fontinfo &fill, const stbtt_fontinfo &outline)
        {
            Plane letters(width(fill, word) + 2 * kMargin, int(kSize * 1.5f) + 2 * kMargin);
            Plane lines(letters.w, letters.h);
            letter(lines, outline, word);
            letter(letters, fill, word);
            for (size_t i = 0; i < letters.v.size(); ++i)
                letters.v[i] = std::max(letters.v[i], lines.v[i]);
            const Plane slab = grown(letters, kSlab), rim = grown(slab, 1);
            // How bright the label's colour is at each place, bottom to top.
            Plane shade(letters.w, letters.h, kRimShade);
            lay(shade, slab, kSlabShade);
            lay(shade, grown(letters, kLine), kLineShade);
            lay(shade, letters, 1.0f);
            lay(shade, lines, kLineShade);

            int left = rim.w, right = 0, top = rim.h, bottom = 0;
            for (int y = 0; y < rim.h; ++y)
                for (int x = 0; x < rim.w; ++x)
                    if (rim.get(x, y) > 0.0f)
                    {
                        left = std::min(left, x), right = std::max(right, x + 1);
                        top = std::min(top, y), bottom = std::max(bottom, y + 1);
                    }
            const float tall = float(bottom - top), wide = float(right - left), step = tall / kHeight;

            Label out;
            out.w = int(std::lround((wide + tall * kLean) / step));
            out.rgba.resize(size_t(out.w) * kHeight * 4u);
            for (int y = 0; y < kHeight; ++y)
                for (int x = 0; x < out.w; ++x)
                {
                    const float down = (y + 0.5f) * step, along = (x + 0.5f) * step - (tall - down) * kLean;
                    uint8_t *const pixel = &out.rgba[(size_t(y) * out.w + x) * 4u];
                    const float sx = left + along - 0.5f, sy = top + down - 0.5f;
                    // The colours run on past the slab, to the margin's ends.
                    constexpr float kPast = kMargin - kSlab - 1;
                    const float at = std::clamp((along + kPast) / (wide + 2.0f * kPast), 0.0f, 1.0f) * (colors.size() - 1);
                    const size_t from = size_t(at), to = std::min(from + 1u, colors.size() - 1u);
                    for (int c = 0; c < 3; ++c)
                        pixel[c] = uint8_t(std::lround(
                            shade.sample(sx, sy) * std::lerp(colors[from][c], colors[to][c], at - from)));
                    pixel[3] = along < -1.0f || along > wide + 1.0f ? 0 : uint8_t(std::lround(255.0f * rim.sample(sx, sy)));
                }
            return out;
        }
    }

    Sheet drawSheet()
    {
        const stbtt_fontinfo fill = face(kBlocklettersFill), outline = face(kBlockletters);
        std::array<Label, tiers::kLabels> labels;
        auto data = std::make_shared<TextureData>();
        for (size_t i = 0; i < labels.size(); ++i)
        {
            labels[i] = draw(tiers::kJudgements[i].popup, colorsOf(int(i)), fill, outline);
            data->width = std::max(data->width, uint32_t(labels[i].w));
        }
        data->height = uint32_t(labels.size() * (kHeight + kGap));
        data->rgba.resize(size_t(data->width) * data->height * 4u);
        data->smooth = true;
        Sheet sheet;
        for (size_t i = 0; i < labels.size(); ++i)
        {
            const size_t row = i * (kHeight + kGap);
            for (size_t y = 0; y < kHeight; ++y)
                std::memcpy(&data->rgba[(row + y) * data->width * 4u], &labels[i].rgba[y * labels[i].w * 4u], labels[i].w * 4u);
            sheet.places[i] = {0.0f, float(row), float(labels[i].w), float(kHeight)};
        }
        sheet.texture = std::move(data);
        return sheet;
    }
}
