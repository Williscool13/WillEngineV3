//
// Created by William on 2026-03-23.
//

#ifndef WILL_ENGINE_PLAYER_SPAWN_COMPONENT_H
#define WILL_ENGINE_PLAYER_SPAWN_COMPONENT_H

#include <glm/vec3.hpp>
#include <entt/entt.hpp>

#include "engine/component_registry.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"
#include "render/shaders/constants_interop.h"


namespace Ballance::Component
{
struct PlayerSpawnComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PlayerSpawnComponent";
    static constexpr Engine::EditorIcon EDITOR_ICON{.textureIndex = SPRITE_PLAYER_SPAWN_BINDLESS_INDEX, .color = {0.2f, 1.0f, 0.3f, 1.0f}};

    int32_t priority{0};
    glm::vec3 offset{0.0f, 0.0f, 0.0f};

    WILL_REFLECT(PlayerSpawnComponent,
        WILL_FIELD(priority),
        WILL_FIELD(offset, .speed = 0.1f))

    Vec3 EditorIconOffset() const { return offset; }

    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};
}

#endif //WILL_ENGINE_PLAYER_SPAWN_COMPONENT_H
