//
// Created by William on 2026-05-14.
//

#ifndef WILL_ENGINE_TEXT_MATERIAL_H
#define WILL_ENGINE_TEXT_MATERIAL_H

#include "core/containers/inline_path.h"
#include "core/containers/inline_string.h"
#include "asset-load/ids/text_material_id.h"
#include "render/shaders/common_interop.h"

namespace Core
{
class TextWriter;
class TextReader;
}

namespace Engine
{
struct TextMaterial
{
    TextMaterialID id{};
    Core::InlineString<128> name{};
    Core::Path sourcePath{};

    float4 colorTint{1.0f, 1.0f, 1.0f, 1.0f};
    float4 outlineColor{0.0f, 0.0f, 0.0f, 0.0f};
    // outlineWidth, shadowSoftness, and shadowOffset are em units
    float outlineWidth{0.0f};
    float shadowSoftness{0.05f};
    float2 shadowOffset{0.0f, 0.0f};
    float4 shadowColor{0.0f, 0.0f, 0.0f, 0.0f};
};

void SerializeTextMaterial(const TextMaterial& mat, Core::TextWriter& w);

TextMaterial DeserializeTextMaterial(const Core::TextReader& r, const Core::Path& sourcePath);
} // Engine

#endif //WILL_ENGINE_TEXT_MATERIAL_H
