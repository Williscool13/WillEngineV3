//
// Created by William on 2026-12-08.
//

#ifndef WILL_ENGINE_BALLANCE_GRAPPLE_COMPONENT_H
#define WILL_ENGINE_BALLANCE_GRAPPLE_COMPONENT_H

#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "engine/core/entity_ref.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
struct GrapplePointComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "GrapplePointComponent";

    float range{14.0f};
    float damping{0.1f};
    float length{10.0f};
    float reelSpeed{4.0f};
    float launchWindow{3.0f};
    Engine::EntityRef marker;
    Engine::EntityRef line;

    WILL_REFLECT(GrapplePointComponent,
        WILL_FIELD(range, .min = 0.0f, .speed = 0.1f),
        WILL_FIELD(damping, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(length, .min = 0.1f, .speed = 0.05f),
        WILL_FIELD(reelSpeed, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(launchWindow, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(marker),
        WILL_FIELD(line))

    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};
/**
 * The rope end fitting, shown hooked into the latched point's eye. Keep it at the scene root; its model's origin bears on the eye and +Y runs along the rope.
 * The point's local Z is the eye's hole axis.
 */
struct GrappleHookEndComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "GrappleHookEndComponent";

    float bearing{0.05f};
    float ropeExit{0.57f};

    WILL_REFLECT(GrappleHookEndComponent,
        WILL_FIELD(bearing, .min = 0.0f, .speed = 0.005f),
        WILL_FIELD(ropeExit, .min = 0.0f, .speed = 0.005f))
};
struct GrappleLaunchRuntime
{
    static constexpr const char* COMPONENT_NAME = "GrappleLaunchRuntime";

    float timeLeft{0.0f};
};
} // Ballance::Component

#endif //WILL_ENGINE_BALLANCE_GRAPPLE_COMPONENT_H
