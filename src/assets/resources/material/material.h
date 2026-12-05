//
// Created by William on 2026-03-09.
//

#ifndef WILL_ENGINE_MATERIALS_H
#define WILL_ENGINE_MATERIALS_H
#include "core/string_id.h"
#include "core/containers/inline_path.h"
#include "core/containers/inline_string.h"
#include "core/memory/handle.h"
#include "assets/ids/material_id.h"
#include "assets/ids/texture_id.h"
#include "assets/resources/sampler/sampler.h"
#include "assets/resources/material/material_type.h"
#include "render/shaders/model_interop.h"

namespace Core
{
class TextWriter;
class TextReader;
}

namespace Assets
{
using MaterialEntryHandle = Core::Handle<MaterialProperties>;

struct MaterialEntry
{
    MaterialID id{MaterialID::INVALID};
    MaterialEntryHandle handle{MaterialEntryHandle::INVALID};
    int32_t refCounter{0};

    // When ref counter is 0, if retireFrame >= renderFrame, then this will be deleted.
    uint64_t retireFrame{INT64_MAX};
};

struct Material
{
    // .wmaterial related properties. Only relevant for user defined materials
    Core::InlineString<128> name;
    MaterialID id;
    Core::Path sourcePath;

    // The MEAT of the material
    MaterialProperties props{};
    TextureID textureRefs[6];
    SamplerDesc samplerDesc[6];
    StringID fragmentShader{"default_lit"_sid};
    StringID lightingShader{"default_pbr"_sid};
    bool bIsRuntimeLoaded{false};

    /** Synthesized from a model's baked material. */
    bool bSynthesized{false};

    bool immutable{false};
};

MaterialID HashMaterial(const Material& m);

void SerializeMaterial(const Material& mat, Core::TextWriter& w, const MaterialTypeRegistry& types);

Material DeserializeMaterial(const Core::TextReader& r, const Core::Path& sourcePath, const MaterialTypeRegistry& types);
} // Assets

#endif //WILL_ENGINE_MATERIALS_H
