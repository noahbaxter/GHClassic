#pragma once

#include "render/scene.h"

#include <cmath>
#include <map>
#include <memory>
#include <utility>

namespace gh2
{
    // Textures with each texel's rgb (0 to 1) put through a turn, each made
    // once for a texture and the key naming its turn, and let go once that
    // texture is drawn from nowhere else.
    template <typename Key>
    class Recolored
    {
    public:
        template <typename Turn>
        std::shared_ptr<const TextureData> operator()(const std::shared_ptr<const TextureData> &texture,
                                                      const Key &key, Turn turn)
        {
            Made &found = m_made[{texture.get(), key}];
            if (found.from == texture)
                return found.to;
            std::erase_if(m_made, [&](const auto &entry)
                          { return &entry.second != &found && entry.second.from.use_count() == 1; });
            auto to = std::make_shared<TextureData>(*texture);
            const auto all = [&](std::vector<uint8_t> &rgba)
            {
                for (size_t i = 0; i + 3u < rgba.size(); i += 4u)
                {
                    float rgb[3] = {rgba[i] / 255.0f, rgba[i + 1] / 255.0f, rgba[i + 2] / 255.0f};
                    turn(rgb);
                    for (int c = 0; c < 3; ++c)
                        rgba[i + c] = static_cast<uint8_t>(std::lround(rgb[c] * 255.0f));
                }
            };
            all(to->rgba);
            for (auto &mip : to->mips)
                all(mip);
            found = {texture, std::move(to)};
            return found.to;
        }

    private:
        struct Made
        {
            std::shared_ptr<const TextureData> from, to;
        };
        std::map<std::pair<const TextureData *, Key>, Made> m_made;
    };
}
