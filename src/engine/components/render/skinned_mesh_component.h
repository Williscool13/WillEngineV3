//
// Created by William on 2026-11-19.
//

#ifndef WILL_ENGINE_SKINNED_MESH_COMPONENT_H
#define WILL_ENGINE_SKINNED_MESH_COMPONENT_H

#include <entt/entt.hpp>

#include "assets/asset_manager_types.h"
#include "assets/ids/material_id.h"
#include "assets/ids/skinned_model_id.h"
#include "core/containers/inline_vector.h"
#include "core/memory/range_allocator.h"
#include "core/reflection/reflection.h"
#include "core/types/math.h"
#include "engine/component_registry.h"

namespace Engine::Component
{
struct SkinnedMeshComponent
{
    static constexpr const char* COMPONENT_NAME = "SkinnedMeshComponent";
    static constexpr size_t MAX_MATERIAL_OVERRIDES = 16;

    struct MaterialOverride
    {
        uint32_t slot{0};
        Assets::MaterialID id{};

        bool operator==(const MaterialOverride&) const = default;

        WILL_REFLECT(MaterialOverride, WILL_FIELD(slot), WILL_FIELD(id))
    };

    Assets::SkinnedModelID modelId{};
    Core::InlineVector<MaterialOverride, MAX_MATERIAL_OVERRIDES> materialOverrides{};

    WILL_REFLECT(SkinnedMeshComponent,
        WILL_FIELD(modelId),
        WILL_FIELD(materialOverrides))

    [[nodiscard]] Assets::MaterialID GetMaterialOverride(uint32_t slot) const;

    void SetMaterialOverride(uint32_t slot, Assets::MaterialID id);

    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};

struct SkinnedMeshRuntime
{
    static constexpr const char* COMPONENT_NAME = "SkinnedMeshRuntime";
    static constexpr uint32_t MAX_PRIMITIVES = 16;

    Assets::SkinnedModelID modelId{};
    Core::InlineVector<SkinnedMeshComponent::MaterialOverride, SkinnedMeshComponent::MAX_MATERIAL_OVERRIDES> materialOverrides{};
    Assets::SkinnedModelHandle model{};
    Core::InlineVector<uint32_t, MAX_PRIMITIVES> deformSlots;
    Core::RangeAllocator::Range instances{};
    Core::RangeAllocator::Range modelRange{};
    Mat4 modelMatrix{1.0f};
    bool bPosed{false};
    bool bSettling{false};
    bool bFailed{false};

    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
};
}

#endif //WILL_ENGINE_SKINNED_MESH_COMPONENT_H
