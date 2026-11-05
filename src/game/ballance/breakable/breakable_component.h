//
// Created by William on 2026-10-17.
//

#ifndef WILL_ENGINE_BALLANCE_BREAKABLE_COMPONENT_H
#define WILL_ENGINE_BALLANCE_BREAKABLE_COMPONENT_H

#include "core/containers/inline_vector.h"
#include "assets/asset_manager_types.h"
#include "engine/component_registry.h"
#include "assets/ids/model_id.h"
#include "engine/core/registry.h"
#include "core/reflection/reflection.h"
#include "core/types/math.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
struct BreakableComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "BreakableComponent";

    Assets::ModelID brokenModelId{};
    /** m/s each shard gains away from the centre of mass. */
    float scatterSpeed{1.0f};
    /** rad/s of spin each shard gains about a random axis, scaled by a random 0.5..1. */
    float scatterSpin{3.0f};
    /** m/s along the contact normal the ball must hit it at to break it; 0 never. */
    float impactBreakSpeed{7.0f};

    WILL_REFLECT(BreakableComponent,
        WILL_FIELD(brokenModelId),
        WILL_FIELD(scatterSpeed, .speed = 0.05f),
        WILL_FIELD(scatterSpin, .speed = 0.1f),
        WILL_FIELD(impactBreakSpeed, .min = 0.0f, .speed = 0.1f))
};

struct BreakableRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "BreakableRuntime";

    Assets::StaticModelHandle model{};
    Core::InlineVector<Assets::PhysicsColliderHandle, 32> colliders{};

    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
};

/** On the ball: its velocity as last seen, from before the physics step that produced this frame's contacts. */
struct ImpactVelocityRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ImpactVelocityRuntime";

    Vec3 velocity{0.0f};

    WILL_REFLECT(ImpactVelocityRuntime, WILL_FIELD(velocity))
};

struct ShatterOnContactTag
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ShatterOnContactTag";
};

struct ShardTag
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ShardTag";
};

struct SelfDestructComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SelfDestructComponent";

    float delay{2.0f};

    WILL_REFLECT(SelfDestructComponent,
        WILL_FIELD(delay, .speed = 0.1f))
};

struct SelfDestructRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SelfDestructRuntime";

    float elapsed{0.0f};

    WILL_REFLECT(SelfDestructRuntime, WILL_FIELD(elapsed))
};
}

#endif //WILL_ENGINE_BALLANCE_BREAKABLE_COMPONENT_H
