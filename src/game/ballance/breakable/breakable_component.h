//
// Created by William on 2026-10-17.
//

#ifndef WILL_ENGINE_BALLANCE_BREAKABLE_COMPONENT_H
#define WILL_ENGINE_BALLANCE_BREAKABLE_COMPONENT_H

#include "core/containers/inline_vector.h"
#include "assets/asset_manager_types.h"
#include "engine/component_registry.h"
#include "assets/ids/model_id.h"
#include "assets/ids/material_id.h"
#include "engine/core/registry.h"
#include "engine/core/entity_ref.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
struct BreakableComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "BreakableComponent";

    Assets::ModelID brokenModelId{};
    float scatterSpeed{1.0f};
    float scatterSpin{3.0f};
    float impactBreakSpeed{7.0f};
    float impactCarry{0.2f};
    /** Above zero, a shard's carry falls off with its distance d from the impact point as 1 / (1 + (d / impactRadius)^2); zero carries every shard alike. */
    float impactRadius{0.0f};
    /** Above zero, each shard weighs its collider's volume times this (kg/m^3); zero splits the body's mass evenly. */
    float shardDensity{0.0f};
    bool bGrappleOnly{false};
    int32_t splitCount{0};

    WILL_REFLECT(BreakableComponent,
        WILL_FIELD(brokenModelId),
        WILL_FIELD(scatterSpeed, .speed = 0.05f),
        WILL_FIELD(scatterSpin, .speed = 0.1f),
        WILL_FIELD(impactBreakSpeed, .min = 0.0f, .speed = 0.1f),
        WILL_FIELD(impactCarry, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(impactRadius, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(shardDensity, .min = 0.0f, .speed = 10.0f),
        WILL_FIELD(bGrappleOnly, .key = "grappleOnly"),
        WILL_FIELD(splitCount, .min = 0.0f, .max = 8.0f))
};

struct BreakableRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "BreakableRuntime";

    Assets::StaticModelHandle model{};
    Core::InlineVector<Assets::PhysicsColliderHandle, 64> colliders{};

    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
};

struct ShatterOnContactTag
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ShatterOnContactTag";
};

/** Breaks on its first contact with a static body once `hold` has been released for `grace` seconds, releasing every constraint parented under `glue`. */
struct LooseShatterComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "LooseShatterComponent";

    Engine::EntityRef hold;
    float grace{0.15f};
    Engine::EntityRef glue;

    WILL_REFLECT(LooseShatterComponent,
        WILL_FIELD(hold),
        WILL_FIELD(grace, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(glue))
};

struct LooseShatterRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "LooseShatterRuntime";

    float looseTime{0.0f};

    WILL_REFLECT(LooseShatterRuntime, WILL_FIELD(looseTime))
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

/**
 * Throwaway rubble started by a sequence's Debris action: `count` pieces over `duration` seconds from a box of half size `extent`,
 * thrown at `velocity` in the entity's frame plus up to `spread` m/s, each deleted after `lifetime` seconds.
 */
struct DebrisBurstComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "DebrisBurstComponent";

    Vec3 extent{1.0f};
    Vec3 velocity{0.0f};
    float spread{1.0f};
    int32_t count{20};
    float duration{1.0f};
    float lifetime{6.0f};
    float sizeMin{0.08f};
    float sizeMax{0.3f};
    Assets::MaterialID material{};

    WILL_REFLECT(DebrisBurstComponent,
        WILL_FIELD(extent, .speed = 0.05f),
        WILL_FIELD(velocity, .speed = 0.05f),
        WILL_FIELD(spread, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(count, .min = 0.0f, .max = 256.0f),
        WILL_FIELD(duration, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(lifetime, .min = 0.0f, .speed = 0.1f),
        WILL_FIELD(sizeMin, .min = 0.01f, .speed = 0.01f),
        WILL_FIELD(sizeMax, .min = 0.01f, .speed = 0.01f),
        WILL_FIELD(material))
};

struct DebrisBurstRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "DebrisBurstRuntime";

    float elapsed{0.0f};
    int32_t spawned{0};

    WILL_REFLECT(DebrisBurstRuntime, WILL_FIELD(elapsed), WILL_FIELD(spawned))
};

struct DebrisRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "DebrisRuntime";

    float age{0.0f};
    float lifetime{0.0f};

    WILL_REFLECT(DebrisRuntime, WILL_FIELD(age), WILL_FIELD(lifetime))
};
}

#endif //WILL_ENGINE_BALLANCE_BREAKABLE_COMPONENT_H
