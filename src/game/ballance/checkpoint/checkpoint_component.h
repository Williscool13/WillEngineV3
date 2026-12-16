//
// Created by William on 2026-03-27.
//

#ifndef WILL_ENGINE_CHECKPOINT_COMPONENT_H
#define WILL_ENGINE_CHECKPOINT_COMPONENT_H

#include <glm/vec3.hpp>

#include "core/string_id.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "engine/core/registry.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"
#include "render/shaders/constants_interop.h"


namespace Ballance::Component
{
struct CheckpointComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "CheckpointComponent";
    static constexpr Engine::EditorIcon EDITOR_ICON{.textureIndex = SPRITE_GENERIC_BINDLESS_INDEX, .color = {0.3f, 0.8f, 1.0f, 1.0f}};

    StringID checkpointId{};
    int32_t priority{0};
    glm::vec3 spawnOffset{0.0f, 0.0f, 0.0f};
    glm::vec3 spawnRotation{0.0f, 0.0f, 0.0f};

    WILL_REFLECT(CheckpointComponent,
        WILL_FIELD(checkpointId),
        WILL_FIELD(priority),
        WILL_FIELD(spawnOffset, .speed = 0.1f),
        WILL_FIELD(spawnRotation, .speed = 0.5f))

    Vec3 EditorIconOffset() const { return spawnOffset; }

    static void OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};
}

#endif //WILL_ENGINE_CHECKPOINT_COMPONENT_H
