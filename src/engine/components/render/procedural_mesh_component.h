//
// Created by William on 2026-03-21.
//

#ifndef WILL_ENGINE_PROCEDURAL_MESH_COMPONENT_H
#define WILL_ENGINE_PROCEDURAL_MESH_COMPONENT_H

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include "engine/core/registry.h"
#include "engine/material_manager.h"
#include "assets/resources/model/model_types.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "engine/components/render_components.h"


namespace Engine::Component
{
struct ProceduralMeshComponent
{
    static constexpr const char* COMPONENT_NAME = "ProceduralMeshComponent";

    Assets::ProceduralParams params;
    Assets::ProceduralRepeat repeat{};
    Assets::MaterialID material{};
    glm::vec3 renderOffset{0.0f};
    glm::quat renderRotation{1.0f, 0.0f, 0.0f, 0.0f};

    WILL_REFLECT(ProceduralMeshComponent,
        WILL_FIELD(params, .key = "type"),
        WILL_FIELD(repeat),
        WILL_FIELD(material),
        WILL_FIELD(renderOffset),
        WILL_FIELD(renderRotation))

    static bool CanAdd(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity);
    static void OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void OnEditPreview(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};

/** Generation requested; StartProceduralMeshLoads kicks the model build. */
struct ProceduralMeshLoadRequest
{
    static constexpr const char* COMPONENT_NAME = "ProceduralMeshLoadRequest";
};

/** Model build in flight; ResolveProceduralMeshLoads binds it once finished. */
struct ProceduralMeshLoadingFlag
{
    static constexpr const char* COMPONENT_NAME = "ProceduralMeshLoadingFlag";
};

void RecreateProceduralMesh(ProceduralMeshComponent& component, Engine::SystemRegistry& registry, entt::entity entity);

const char* ProceduralShapeName(size_t index);
}

#endif //WILL_ENGINE_PROCEDURAL_MESH_COMPONENT_H
