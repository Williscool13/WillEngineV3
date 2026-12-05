//
// Created by William on 2026-12-05.
//

#ifndef WILL_ENGINE_GRATING_MATERIAL_H
#define WILL_ENGINE_GRATING_MATERIAL_H

#include <cstdint>

#include <glm/glm.hpp>

#include "core/reflection/reflection.h"

namespace Assets
{
class MaterialTypeRegistry;
}

namespace Ballance
{
inline constexpr uint32_t MATERIAL_TYPE_GRATING = 1;
inline constexpr uint32_t MATERIAL_OPACITY_GRATING = 1;

/** Lengths in UV units. LoadGrating in shaders/game/grating_common.slang reads this layout. */
struct GratingMaterial
{
    glm::vec4 color{0.2f, 0.21f, 0.22f, 1.0f};
    float metallic{0.6f};
    float roughness{0.65f};
    float barPitch{0.2f};
    float barWidth{0.04f};
    float barHeight{0.15f};
    float rodPitch{0.5f};
    float rodWidth{0.03f};
    float rodHeight{0.06f};
    float cavity{0.6f};
    float metresPerUV{0.2f};
    float edgeRadius{0.0075f};
    float wear{0.5f};
    float variation{0.15f};

    WILL_REFLECT(GratingMaterial,
        WILL_FIELD(color),
        WILL_FIELD(metallic, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(roughness, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(barPitch, .min = 0.001f, .speed = 0.001f),
        WILL_FIELD(barWidth, .min = 0.0f, .speed = 0.001f),
        WILL_FIELD(barHeight, .min = 0.0f, .speed = 0.001f),
        WILL_FIELD(rodPitch, .min = 0.001f, .speed = 0.001f),
        WILL_FIELD(rodWidth, .min = 0.0f, .speed = 0.001f),
        WILL_FIELD(rodHeight, .min = 0.0f, .speed = 0.001f),
        WILL_FIELD(cavity, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(metresPerUV, .min = 0.0001f, .speed = 0.001f),
        WILL_FIELD(edgeRadius, .min = 0.0f, .speed = 0.0005f),
        WILL_FIELD(wear, .min = 0.0f, .max = 1.0f),
        WILL_FIELD(variation, .min = 0.0f, .max = 1.0f))
};

void RegisterMaterialTypes(Assets::MaterialTypeRegistry& types);
}

#endif //WILL_ENGINE_GRATING_MATERIAL_H
