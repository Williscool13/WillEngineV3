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

/**
 * Fires once, on the first new contact closing at `minSpeed` or more, after `hold` has been released for `grace` seconds.
 * With `bWhileHeld` the contact may come while `hold` still holds; `bReleasesHold` then lets it go.
 */
struct ImpactTriggerComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ImpactTriggerComponent";

    float minSpeed{0.0f};
    bool bStaticOnly{false};
    Engine::EntityRef hold;
    float grace{0.0f};
    bool bWhileHeld{false};
    bool bReleasesHold{false};

    WILL_REFLECT(ImpactTriggerComponent,
        WILL_FIELD(minSpeed, .min = 0.0f, .speed = 0.1f),
        WILL_FIELD(bStaticOnly),
        WILL_FIELD(hold),
        WILL_FIELD(grace, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(bWhileHeld),
        WILL_FIELD(bReleasesHold))
};

struct ImpactTriggerRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ImpactTriggerRuntime";

    float looseTime{0.0f};
    bool bFired{false};
    // set by the Shatter sequence action: fires next update as a hit at `firePoint`, whatever holds it
    bool bFireRequested{false};
    Vec3 firePoint{0.0f};

    WILL_REFLECT(ImpactTriggerRuntime, WILL_FIELD(looseTime), WILL_FIELD(bFired), WILL_FIELD(bFireRequested), WILL_FIELD(firePoint))
};

struct ImpactRequest
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ImpactRequest";

    Vec3 point{0.0f};
    // from this body into the other
    Vec3 normal{0.0f};
    float speed{0.0f};

    WILL_REFLECT(ImpactRequest, WILL_FIELD(point), WILL_FIELD(normal), WILL_FIELD(speed))
};

/**
 * Releases every constraint parented under `glue`, then breaks.
 */
struct BreakOnImpactComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "BreakOnImpactComponent";

    Engine::EntityRef glue;

    WILL_REFLECT(BreakOnImpactComponent, WILL_FIELD(glue))
};

/**
 * The collider keeps its undented shape.
 */
struct DentOnImpactComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "DentOnImpactComponent";

    float depth{0.45f};
    float radius{1.2f};

    WILL_REFLECT(DentOnImpactComponent,
        WILL_FIELD(depth, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(radius, .min = 0.0f, .speed = 0.01f))
};

/**
 * Breaks a thick tube into `count` curved shards of its wall. With `loose` above zero only that many shards nearest the impact break off
 * and the rest stays one piece.
 */
struct ShatterOnImpactComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ShatterOnImpactComponent";

    int32_t count{6};
    int32_t loose{0};
    uint32_t seed{0};
    float scatterSpeed{1.5f};
    float scatterSpin{3.0f};

    WILL_REFLECT(ShatterOnImpactComponent,
        WILL_FIELD(count, .min = 2.0f, .max = 16.0f),
        WILL_FIELD(loose, .min = 0.0f, .max = 15.0f),
        WILL_FIELD(seed),
        WILL_FIELD(scatterSpeed, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(scatterSpin, .min = 0.0f, .speed = 0.1f))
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
