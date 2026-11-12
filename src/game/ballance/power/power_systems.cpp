//
// Created by William on 2026-11-09.
//

#include "power_systems.h"

#include <tracy/Tracy.hpp>

#include "engine/engine_api.h"
#include "engine/components/core_components.h"
#include "engine/components/render_components.h"
#include "engine/components/render/light_components.h"
#include "engine/include/engine_context.h"
#include "engine/systems/render_systems.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/power/power_component.h"

namespace Ballance
{
bool IsPowered(const Engine::SystemRegistry& registry, entt::entity entity)
{
    for (entt::entity e = entity; e != entt::null;) {
        if (const auto* group = registry.TryGet<Component::PowerGroupComponent>(e)) {
            const auto* run = registry.TryGet<Component::PowerGroupRuntime>(e);
            return run ? run->bPowered : group->bPoweredAtStart;
        }
        const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(e);
        e = hierarchy ? hierarchy->parent : entt::null;
    }
    return true;
}

void SetPowered(Engine::SystemRegistry& registry, entt::entity group, bool bPowered)
{
    if (group == entt::null || !registry.Has<Component::PowerGroupComponent>(group)) { return; }
    registry.Set<Component::PowerGroupRuntime>(group, Component::PowerGroupRuntime{.bPowered = bPowered});

    const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(group);
    const entt::entity radio = hierarchy ? hierarchy->parent : entt::null;
    if (!bPowered || radio == entt::null || !registry.Has<Component::PowerRadioTag>(radio)) { return; }
    for (const auto& [sibling, siblingGroup, siblingHierarchy] : registry.View<Component::PowerGroupComponent, Component::HierarchyComponent>().each()) {
        if (sibling != group && siblingHierarchy.parent == radio) {
            registry.Set<Component::PowerGroupRuntime>(sibling, Component::PowerGroupRuntime{.bPowered = false});
        }
    }
}

void UpdateIndicators(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    for (const auto& [entity, indicator] : registry.View<Component::IndicatorComponent>().each()) {
        const entt::entity group = indicator.group.Get(state, registry);
        const bool bOn = IsPowered(registry, group != entt::null ? group : entity);
        Component::SwitchLight(registry, entity, bOn);
        auto* flags = registry.TryGetMut<Component::RenderFlagsRuntime>(entity);
        const auto* authored = registry.TryGet<Component::RenderFlagsComponent>(entity);
        if (!flags || !authored || flags->bVisible == (bOn && authored->bVisible)) { continue; }
        flags->bVisible = bOn && authored->bVisible;
        Engine::EvaluateInstanceRenderState(state, entity, registry);
    }
}
} // Ballance
