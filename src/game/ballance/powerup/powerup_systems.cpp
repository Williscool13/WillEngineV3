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
#include "game/ballance/progress/progress_systems.h"

namespace Ballance
{
static void Collect(Engine::SystemRegistry& registry, PhysicsCharacter& character, entt::entity pickup, const Component::PowerupComponent& powerup)
{
    switch (powerup.type) {
        case Component::PowerupType::AirJump:
            character.SetAirJumps(std::max(character.GetAirJumps(), powerup.count));
            break;
        case Component::PowerupType::Grapple:
            character.GetGrapple().bUnlocked = true;
            break;
    }

    registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = pickup});
    for (const auto& [child, hierarchy] : registry.View<Component::HierarchyComponent>().each()) {
        if (hierarchy.parent == pickup) {
            registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = child});
        }
    }
}

void CollectPowerups(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    if (!character) { return; }
    const entt::entity ball = character->GetEntity();
    const uint64_t flags = GetProgressFlags(registry);

    for (const auto& [pickup, powerup] : registry.View<Component::PowerupComponent>().each()) {
        if (IsProgressFlagSet(flags, powerup.flag)) { Collect(registry, *character, pickup, powerup); }
    }

    for (const Engine::Contact& contact : registry.Service<Engine::ContactIndex>().ContactsOf(ball)) {
        const entt::entity pickup = contact.other;
        if (!contact.bNew || pickup == entt::null || !registry.Has<Component::PowerupComponent>(pickup)) { continue; }

        const auto& powerup = registry.Get<Component::PowerupComponent>(pickup);
        if (IsProgressFlagSet(flags, powerup.flag)) { continue; }
        Collect(registry, *character, pickup, powerup);
        if (powerup.flag >= 0) { SetProgressFlag(registry, static_cast<uint32_t>(powerup.flag)); }
    }
}
} // Ballance
