//
// Created by William on 2026-12-05.
//

#include "material_type.h"

#include <algorithm>
#include <cassert>

#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"

namespace Assets
{
void MaterialTypeRegistry::Register(const MaterialTypeInfo& info)
{
    assert(info.typeId != MATERIAL_TYPE_NONE);
    for (MaterialTypeInfo& existing : types) {
        if (existing.typeId == info.typeId) {
            existing = info;
            return;
        }
    }
    types.PushBack(info);
}

const MaterialTypeInfo* MaterialTypeRegistry::Find(uint32_t typeId) const
{
    for (const MaterialTypeInfo& info : types) {
        if (info.typeId == typeId) { return &info; }
    }
    return nullptr;
}

const MaterialTypeInfo* MaterialTypeRegistry::Find(std::string_view name) const
{
    for (const MaterialTypeInfo& info : types) {
        if (info.name.View() == name) { return &info; }
    }
    return nullptr;
}

void ApplyMaterialType(MaterialProperties& props, StringID& fragmentShader, const MaterialTypeInfo& info)
{
    props.materialType = info.typeId;
    props.opacityType = info.opacityType;
    if (info.opacityType != MATERIAL_OPACITY_TEXTURE) {
        props.alphaProperties.y = static_cast<float>(MATERIAL_ALPHA_CUTOUT);
    }
    std::memcpy(props.blob, info.defaults, MATERIAL_BLOB_BYTES);
    fragmentShader = info.fragmentShader;
}

void SerializeMaterialBlob(const MaterialTypeInfo& info, const MaterialProperties& props, Core::TextWriter& w)
{
    const uint8_t* blob = reinterpret_cast<const uint8_t*>(props.blob);
    for (const MaterialTypeField& f : info.fields) {
        const char* key = f.key.c_str();
        const uint8_t* p = blob + f.offset;
        switch (f.kind) {
            case MaterialFieldKind::Float: w.Key(key, *reinterpret_cast<const float*>(p)); break;
            case MaterialFieldKind::Int: w.Key(key, *reinterpret_cast<const int32_t*>(p)); break;
            case MaterialFieldKind::UInt: w.Key(key, *reinterpret_cast<const uint32_t*>(p)); break;
            case MaterialFieldKind::Vec2: w.Key(key, *reinterpret_cast<const glm::vec2*>(p)); break;
            case MaterialFieldKind::Vec3: w.Key(key, *reinterpret_cast<const glm::vec3*>(p)); break;
            case MaterialFieldKind::Color: w.Key(key, *reinterpret_cast<const glm::vec4*>(p)); break;
        }
    }
}

void DeserializeMaterialBlob(const MaterialTypeInfo& info, MaterialProperties& props, const Core::TextReader& r)
{
    uint8_t* blob = reinterpret_cast<uint8_t*>(props.blob);
    std::memcpy(blob, info.defaults, MATERIAL_BLOB_BYTES);
    for (const MaterialTypeField& f : info.fields) {
        const char* key = f.key.c_str();
        uint8_t* p = blob + f.offset;
        switch (f.kind) {
            case MaterialFieldKind::Float: *reinterpret_cast<float*>(p) = r.Float(key, *reinterpret_cast<float*>(p)); break;
            case MaterialFieldKind::Int: *reinterpret_cast<int32_t*>(p) = r.Int(key, *reinterpret_cast<int32_t*>(p)); break;
            case MaterialFieldKind::UInt: *reinterpret_cast<uint32_t*>(p) = r.UInt(key, *reinterpret_cast<uint32_t*>(p)); break;
            case MaterialFieldKind::Vec2: *reinterpret_cast<glm::vec2*>(p) = r.Vec2(key, *reinterpret_cast<glm::vec2*>(p)); break;
            case MaterialFieldKind::Vec3: *reinterpret_cast<glm::vec3*>(p) = r.Vec3(key, *reinterpret_cast<glm::vec3*>(p)); break;
            case MaterialFieldKind::Color: *reinterpret_cast<glm::vec4*>(p) = r.Vec4(key, *reinterpret_cast<glm::vec4*>(p)); break;
        }
    }
}

bool SetMaterialBlobField(const MaterialTypeInfo& info, MaterialProperties& props, std::string_view key, const float* values, uint32_t count)
{
    for (const MaterialTypeField& f : info.fields) {
        if (f.key.View() != key) { continue; }
        uint8_t* p = reinterpret_cast<uint8_t*>(props.blob) + f.offset;
        if (count == 0) { return true; }
        switch (f.kind) {
            case MaterialFieldKind::Float: *reinterpret_cast<float*>(p) = values[0]; break;
            case MaterialFieldKind::Int: *reinterpret_cast<int32_t*>(p) = static_cast<int32_t>(values[0]); break;
            case MaterialFieldKind::UInt: *reinterpret_cast<uint32_t*>(p) = static_cast<uint32_t>(values[0]); break;
            case MaterialFieldKind::Vec2:
            case MaterialFieldKind::Vec3:
            case MaterialFieldKind::Color: {
                const uint32_t width = f.kind == MaterialFieldKind::Vec2 ? 2 : f.kind == MaterialFieldKind::Vec3 ? 3 : 4;
                std::memcpy(p, values, sizeof(float) * std::min(width, count));
                break;
            }
        }
        return true;
    }
    return false;
}
} // Assets
