//
// Created by William on 2026-12-06.
//

#include "powerup_systems.h"

#include <algorithm>

#include "engine/engine_api.h"
#include "engine/components/core_components.h"
#include "engine/include/engine_context.h"
#include "game/ballance/state.h"
#include "game/ballance/powerup/powerup_component.h"

namespace Ballance
{
void CollectPowerups(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    if (!character) { return; }
    const entt::entity ball = character->GetEntity();

    for (const auto& event : state->physics.resolvedAddedEvents) {
        if (event.e1 != ball && event.e2 != ball) { continue; }
        const entt::entity pickup = event.e1 == ball ? event.e2 : event.e1;
        if (pickup == entt::null || !registry.Has<Component::PowerupComponent>(pickup)) { continue; }

        const auto& powerup = registry.Get<Component::PowerupComponent>(pickup);
        switch (powerup.type) {
            case Component::PowerupType::AirJump:
                character->SetAirJumps(std::max(character->GetAirJumps(), powerup.count));
                break;
            case Component::PowerupType::Grapple:
                character->GetGrapple().bUnlocked = true;
                break;
        }

        registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = pickup});
        for (const auto& [child, hierarchy] : registry.View<Component::HierarchyComponent>().each()) {
            if (hierarchy.parent == pickup) {
                registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = child});
            }
        }
    }
}
} // Ballance
