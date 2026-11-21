//
// Created by William on 2026-03-26.
//

#include "checkpoint_systems.h"

#include <glm/gtc/quaternion.hpp>

#include "engine/engine_api.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/physics/physics_components.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/state.h"
#include "game/ballance/checkpoint/checkpoint_component.h"
#include "game/ballance/checkpoint/death_zone_component.h"
#include "game/ballance/checkpoint/player_spawn_component.h"
#include "render/shaders/constants_interop.h"

namespace Ballance
{
#if WILL_EDITOR
static void PushSpawnSprite(Core::ArenaVector<Render::Sprite>& sprites, const Vec3& position, const Vec4& color, uint64_t stableId, uint32_t textureIndex)
{
    sprites.PushBack(Render::Sprite{
        .worldPosition = position,
        .pixelSize = 0.5f,
        .color = color,
        .stableId = stableId,
        .textureIndex = textureIndex,
        .samplerIndex = ASSET_SAMPLER_NEAREST_BINDLESS_INDEX,
        .billboard = true,
    });
}

void GatherSpawnSprites(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Core::ArenaVector<Render::Sprite>& sprites = registry.FrameMut<Render::ViewFamilySprites>().sprites;
    for (const auto& [entity, spawn, transform, stable] : registry.View<Component::PlayerSpawnComponent, Component::TransformComponent, Component::StableIdComponent>().each()) {
        PushSpawnSprite(sprites, transform.translation + spawn.offset, {0.2f, 1.0f, 0.3f, 1.0f}, stable.id.id, SPRITE_PLAYER_SPAWN_BINDLESS_INDEX);
    }
    for (const auto& [entity, checkpoint, transform, stable] : registry.View<Component::CheckpointComponent, Component::TransformComponent, Component::StableIdComponent>().each()) {
        PushSpawnSprite(sprites, transform.translation + checkpoint.spawnOffset, {0.3f, 0.8f, 1.0f, 1.0f}, stable.id.id, SPRITE_GENERIC_BINDLESS_INDEX);
    }
}
#endif

void ConnectCheckpointObservers(Engine::Registry& registry)
{
    registry.ConnectConstruct<Component::CheckpointComponent, &Component::CheckpointComponent::OnConstruct>();
}

void DisconnectCheckpointObservers(Engine::Registry& registry)
{
    registry.DisconnectConstruct<Component::CheckpointComponent, &Component::CheckpointComponent::OnConstruct>();
}

void CheckpointUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    for (const auto& event : state->physics.resolvedAddedEvents) {
        entt::entity checkpointEntity = entt::null;
        if (event.e1 != entt::null && registry.Has<Component::CheckpointComponent>(event.e1)) {
            checkpointEntity = event.e1;
        } else if (event.e2 != entt::null && registry.Has<Component::CheckpointComponent>(event.e2)) {
            checkpointEntity = event.e2;
        }

        if (checkpointEntity != entt::null) {
            const auto& checkpoint = registry.Get<Component::CheckpointComponent>(checkpointEntity);
            if (checkpoint.priority > state->scene.currentCheckpointPriority) {
                state->scene.currentCheckpointId = checkpoint.checkpointId;
                state->scene.currentCheckpointPriority = checkpoint.priority;
            }
        }
    }
}

void DeathZoneUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    if (!character) { return; }

    const entt::entity playerEntity = character->GetEntity();
    if (playerEntity == entt::null) { return; }

    for (const auto& event : state->physics.resolvedAddedEvents) {
        bool playerInvolved = (event.e1 == playerEntity || event.e2 == playerEntity);
        if (!playerInvolved) { continue; }

        entt::entity otherEntity = (event.e1 == playerEntity) ? event.e2 : event.e1;
        if (otherEntity == entt::null) { continue; }
        if (!registry.Has<Component::DeathZoneTag>(otherEntity)) { continue; }

        // Find the active checkpoint entity
        entt::entity checkpointEntity = entt::null;
        auto checkpointView = registry.View<Component::CheckpointComponent,Component::TransformComponent>();
        for (auto entity : checkpointView) {
            const auto& cp = checkpointView.get<Component::CheckpointComponent>(entity);
            if (cp.checkpointId == state->scene.currentCheckpointId) {
                checkpointEntity = entity;
                break;
            }
        }

        if (checkpointEntity == entt::null) { break; }

        const auto& checkpoint = registry.Get<Component::CheckpointComponent>(checkpointEntity);
        const auto& checkpointTransform = registry.Get<Component::TransformComponent>(checkpointEntity);

        auto& playerTransform = registry.GetMut<Component::TransformComponent>(playerEntity);
        playerTransform.translation = checkpointTransform.translation + checkpoint.spawnOffset;
        playerTransform.rotation = glm::quat(glm::radians(checkpoint.spawnRotation));

        registry.Set<Component::TeleportPhysicsTransformRequest>(playerEntity);
        registry.Set<Component::SetVelocityRequest>(playerEntity);
        state->requests.RequestRenderReset(Render::RenderReset::Cut);

        break;
    }
}
} // Ballance
