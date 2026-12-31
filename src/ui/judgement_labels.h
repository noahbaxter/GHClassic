#pragma once

// The hit timing labels' picture (ui/judgements.h), drawn from the traced
// Blockletters: each word in its colour, the face's outline over it in a
// darker one, on a slab of a darker one still, leaning.

#include "gameplay/engine/tiers.h"
#include "render/frame.h"

#include <array>
#include <memory>

namespace gh2::judgements
{
    struct Sheet
    {
        std::shared_ptr<const TextureData> texture;
        // Each label's place on it, x y w h in pixels.
        std::array<std::array<float, 4>, tiers::kLabels> places{};
    };

    Sheet drawSheet();
}
