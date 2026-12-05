//
// Created by William on 2026-12-05.
//

#ifndef WILL_ENGINE_CHAIN_LINK_MATERIAL_H
#define WILL_ENGINE_CHAIN_LINK_MATERIAL_H

#include <cstdint>

#include <glm/glm.hpp>

#include "core/reflection/reflection.h"

namespace Ballance
{
inline constexpr uint32_t MATERIAL_TYPE_CHAIN_LINK = 2;
inline constexpr uint32_t MATERIAL_OPACITY_CHAIN_LINK = 2;

/** One diamond per UV tile, lengths in UV units. LoadChainLink in shaders/game/chain_link_common.slang reads this layout. */
struct ChainLinkMaterial
{
    glm::vec4 color{0.62f, 0.63f, 0.64f, 1.0f};
    float metallic{0.9f};
    float roughness{0.6f};
    float wireRadius{0.03f};
    float weave{0.6f};
    float variation{0.1f};
    float metresPerUV{0.06f};

    WILL_REFLECT(ChainLinkMaterial,
        WILL_FIELD(color),
        WILL_FIELD(metallic, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(roughness, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(wireRadius, .min = 0.0f, .max = 0.35f, .speed = 0.001f),
        WILL_FIELD(weave, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(variation, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(metresPerUV, .min = 0.0001f, .speed = 0.001f))
};
}

#endif //WILL_ENGINE_CHAIN_LINK_MATERIAL_H
