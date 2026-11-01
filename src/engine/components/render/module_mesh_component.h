//
// Created by William on 2026-07-31.
//

#ifndef WILL_ENGINE_MODULE_MESH_COMPONENT_H
#define WILL_ENGINE_MODULE_MESH_COMPONENT_H

#include <glm/glm.hpp>
#include <entt/entt.hpp>

#include "engine/core/registry.h"
#include "asset-load/ids/material_id.h"
#include "asset-load/resources/model/model_types.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "core/containers/array.h"
#include "core/reflection/reflection.h"


namespace Engine::Component
{
/**
 * A script-authored kit piece: ModuleParams parts baked into one content-hashed model with one
 * primitive per material slot (parts sharing a slot merge). slotMaterials re-skins per instance at
 * resolve time; an invalid slot material falls back to the default material. Modules deliberately
 * have no collider asset: attach a few per-part procedural collider shapes on the PhysicsBodyDesc.
 */
struct ModuleMeshComponent
{
    static constexpr const char* COMPONENT_NAME = "ModuleMeshComponent";

    Engine::ModuleParams params{};
    Core::Array<Engine::MaterialID, Engine::MAX_MODULE_SLOTS> slotMaterials{};
    glm::vec3 renderOffset{0.0f};
    glm::quat renderRotation{1.0f, 0.0f, 0.0f, 0.0f};

    WILL_REFLECT(ModuleMeshComponent,
        WILL_FIELD(params),
        WILL_FIELD(slotMaterials),
        WILL_FIELD(renderOffset),
        WILL_FIELD(renderRotation))

    static bool CanAdd(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity);
    static void OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};

/** Generation requested; ModuleMeshPendingKickoff kicks the model build. */
struct ModuleMeshLoadRequest
{
    static constexpr const char* COMPONENT_NAME = "ModuleMeshLoadRequest";
};

/** Model build in flight; ModuleMeshLoadResolve binds it once finished. */
struct ModuleMeshLoadingFlag
{
    static constexpr const char* COMPONENT_NAME = "ModuleMeshLoadingFlag";
};
}

#endif //WILL_ENGINE_MODULE_MESH_COMPONENT_H
