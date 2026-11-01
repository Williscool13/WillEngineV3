//
// Created by William on 2025-12-22.
//

#include "debug_system.h"

#include <tracy/Tracy.hpp>

#include "audio/audio_manager.h"
#include "engine/include/engine_context.h"
#include "engine/engine_api.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/debug_gizmo_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "game/ballance/debug/debug_components.h"
#include "game/ballance/fwd_components.h"
#include "game/input/game_actions.h"
#include "physics/physics_world.h"
#include "platform/paths.h"

namespace Ballance
{
void DebugUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (state->input.GetActionState(Game::Actions::ACTION_DEBUG_PLAY_MUSIC).pressed) {
        auto musicPath = Platform::GetAssetPath() / "audio/the_entertainer.ogg";
        auto _musicPath = Core::Path(musicPath);
        Core::Handle<Audio::WillAudio> testMusic = registry.ServiceMut<Audio::AudioManager>().LoadAudio("test_music", _musicPath);
        registry.ServiceMut<Audio::AudioManager>().PlayMusic(testMusic);
    }
    if (state->input.GetActionState(Game::Actions::ACTION_DEBUG_MUSIC_VOL_LOW).pressed) {
        registry.ServiceMut<Audio::AudioManager>().SetMusicVolume(0.25f);
    }
    if (state->input.GetActionState(Game::Actions::ACTION_DEBUG_MUSIC_VOL_FULL).pressed) {
        registry.ServiceMut<Audio::AudioManager>().SetMusicVolume(1.0f);
    }
}

void DebugProcessPhysicsCollisions(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    for (const entt::entity entity : registry.View<Component::AntiGravityTag>()) {
        registry.Remove<Component::AntiGravityTag>(entity);
    }

    for (const auto& event : state->physics.resolvedAddedEvents) {
        entt::entity e1 = event.e1;
        entt::entity e2 = event.e2;
        if (e1 == entt::null || e2 == entt::null) continue;

        if (registry.Has<Component::FloorTag>(e2))
            registry.Set<Component::AntiGravityTag>(e1);
        else if (registry.Has<Component::FloorTag>(e1))
            registry.Set<Component::AntiGravityTag>(e2);
    }


}

void DebugApplyGroundForces(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::AntiGravityTag, Component::PhysicsBodyRuntime>();
    for (const auto& [entity, body] : view.each()) {
        registry.Service<Physics::PhysicsWorld>().AddImpulse(body.bodyID, Vec3(0, 100.0f, 0));
    }
}

#ifdef WDEBUG
void DebugRender(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Render::ViewFamilyDebugDraws& debugDraws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    auto view = registry.View<Component::DebugGizmoComponent, Component::TransformComponent>();
    for (auto entity : view) {
        auto& gizmo = view.get<Component::DebugGizmoComponent>(entity);
        auto& transform = view.get<Component::TransformComponent>(entity);

        switch (gizmo.shape) {
        case Component::DebugGizmoShape::Sphere:
            DEBUG_ADD_SPHERE(debugDraws.debugSpheres, Render::DebugSphere{
                .center = transform.translation,
                .radius = gizmo.extents.x,
                .color = gizmo.color,
                .width = gizmo.lineWidth,
            });
            break;
        case Component::DebugGizmoShape::Box:
            DEBUG_ADD_BOX(debugDraws.debugBoxes, Render::DebugBox{
                .center = transform.translation,
                .extents = gizmo.extents,
                .rotation = transform.rotation,
                .color = gizmo.color,
                .width = gizmo.lineWidth,
            });
            break;
        default:
            break;
        }
    }
}
#endif
} // Ballance
