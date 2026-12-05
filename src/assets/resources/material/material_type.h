//
// Created by William on 2026-12-05.
//

#ifndef WILL_ENGINE_MATERIAL_TYPE_H
#define WILL_ENGINE_MATERIAL_TYPE_H

#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

#include <glm/glm.hpp>

#include "core/string_id.h"
#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "core/containers/span.h"
#include "core/reflection/reflection.h"
#include "render/shaders/model_interop.h"

namespace Core
{
class TextWriter;
class TextReader;
}

namespace Assets
{
enum class MaterialFieldKind : uint8_t
{
    Float,
    Int,
    UInt,
    Vec2,
    Vec3,
    Color,
};

struct MaterialTypeField
{
    Core::InlineString<32> key;
    uint32_t offset{0};
    MaterialFieldKind kind{MaterialFieldKind::Float};
    float min{0.0f};
    float max{0.0f};
    float speed{0.0f};
};

struct MaterialTypeInfo
{
    Core::InlineString<32> name;
    /** Saved in .wsmesh: a stable game constant. */
    uint32_t typeId{MATERIAL_TYPE_NONE};
    uint32_t opacityType{MATERIAL_OPACITY_TEXTURE};
    StringID fragmentShader{};
    Core::InlineVector<MaterialTypeField, 24> fields;
    uint8_t defaults[MATERIAL_BLOB_BYTES]{};
};

class MaterialTypeRegistry
{
public:
    void Register(const MaterialTypeInfo& info);

    void Clear() { types.Clear(); }

    [[nodiscard]] const MaterialTypeInfo* Find(uint32_t typeId) const;

    [[nodiscard]] const MaterialTypeInfo* Find(std::string_view name) const;

    [[nodiscard]] Core::Span<const MaterialTypeInfo> All() const { return {types.Data(), types.Size()}; }

private:
    Core::InlineVector<MaterialTypeInfo, 16> types;
};

/** Also resets the blob to the type's defaults and makes non-texture opacity types cutout. */
void ApplyMaterialType(MaterialProperties& props, StringID& fragmentShader, const MaterialTypeInfo& info);

void SerializeMaterialBlob(const MaterialTypeInfo& info, const MaterialProperties& props, Core::TextWriter& w);

void DeserializeMaterialBlob(const MaterialTypeInfo& info, MaterialProperties& props, const Core::TextReader& r);

/** @return false if the type has no field named key */
bool SetMaterialBlobField(const MaterialTypeInfo& info, MaterialProperties& props, std::string_view key, const float* values, uint32_t count);

template<typename M>
consteval MaterialFieldKind MaterialFieldKindOf()
{
    if constexpr (std::is_same_v<M, float>) { return MaterialFieldKind::Float; }
    else if constexpr (std::is_same_v<M, int32_t>) { return MaterialFieldKind::Int; }
    else if constexpr (std::is_same_v<M, uint32_t>) { return MaterialFieldKind::UInt; }
    else if constexpr (std::is_same_v<M, glm::vec2>) { return MaterialFieldKind::Vec2; }
    else if constexpr (std::is_same_v<M, glm::vec3>) { return MaterialFieldKind::Vec3; }
    else if constexpr (std::is_same_v<M, glm::vec4>) { return MaterialFieldKind::Color; }
    else {
        static_assert(std::is_same_v<M, uint32_t>, "material blob fields are float, int32, uint32, vec2, vec3 or vec4 (color)");
        return MaterialFieldKind::UInt;
    }
}

template<Core::Reflected T>
MaterialTypeInfo DescribeMaterialType(const char* name, uint32_t typeId, StringID fragmentShader, uint32_t opacityType)
{
    static_assert(sizeof(T) <= MATERIAL_BLOB_BYTES, "material blob struct exceeds MATERIAL_BLOB_BYTES; raise MATERIAL_BLOB_VEC4S");
    static_assert(std::is_trivially_copyable_v<T>);
    MaterialTypeInfo info{};
    info.name = Core::InlineString<32>(name);
    info.typeId = typeId;
    info.opacityType = opacityType;
    info.fragmentShader = fragmentShader;
    const T def{};
    std::memcpy(info.defaults, &def, sizeof(T));
    Core::ForEachField<T>([&info, &def](const auto& f) {
        using M = Core::FieldMemberType<decltype(f)>;
        MaterialTypeField field{};
        field.key = Core::InlineString<32>(f.Key());
        field.offset = static_cast<uint32_t>(reinterpret_cast<const uint8_t*>(&(def.*f.member)) - reinterpret_cast<const uint8_t*>(&def));
        field.kind = MaterialFieldKindOf<M>();
        field.min = f.attrs.min;
        field.max = f.attrs.max;
        field.speed = f.attrs.speed;
        info.fields.PushBack(field);
    });
    return info;
}
} // Assets

#endif //WILL_ENGINE_MATERIAL_TYPE_H
