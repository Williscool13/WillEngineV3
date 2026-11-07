//
// Created by William on 2026-10-24.
//

#include "cane_lift_systems.h"

#include <glm/gtc/quaternion.hpp>
#include <tracy/Tracy.hpp>

#include "core/containers/arena_fixed_vector.h"
#include "core/time/time_frame.h"
#include "engine/engine_api.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_components.h"
#include "engine/include/engine_context.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/cane/cane_lift_component.h"
#include "game/ballance/lava/lava_component.h"
#include "game/ballance/lava/lava_systems.h"
#include "game/ballance/sequence/sequence_systems.h"
#include "physics/physics_world.h"

namespace Ballance
{
static constexpr float LOST_SINK_DEPTH = 0.6f;
static constexpr float LOST_DISSOLVE_SECONDS = 1.5f;
static constexpr float LOST_TILT_DEGREES = 25.0f;

static void ApplyRequestRebuild(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const entt::entity& cart)
{
    if (registry.Valid(cart)) { Component::PhysicsBodyDesc::RequestRebuild(registry, cart); }
}

static void ApplyResume(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const entt::entity& cart)
{
    if (registry.Valid(cart)) { Component::PhysicsBodyDesc::Resume(registry, cart); }
}

static void CaptureCarts(Engine::SystemRegistry& registry)
{
    auto view = registry.View<Component::CaneCartComponent, Component::TransformComponent, Component::PathMoverComponent, Component::PhysicsBodyDesc>(
        entt::exclude<Component::CaneCartRuntime>);
    for (const auto& [entity, link, transform, mover, desc] : view.each()) {
        registry.Set<Component::CaneCartRuntime>(entity, Component::CaneCartRuntime{.parkTranslation = transform.translation, .parkRotation = transform.rotation, .parkScale = transform.scale});
        registry.Set<Component::DissolveKeepTag>(entity);
    }
}

static void ClipOn(Engine::SystemRegistry& registry, entt::entity cart, Component::CaneCartRuntime& runtime, float carry)
{
    registry.Set<Component::PathMoverRuntime>(cart, Component::PathMoverRuntime{.waitTimer = -carry});
    runtime.phase = Component::CaneCartPhase::Lifting;
}

static void Release(Engine::EngineContext* ctx, Engine::SystemRegistry& registry, entt::entity cart, Component::CaneCartRuntime& runtime, const Component::CaneLiftComponent& lift)
{
    const auto& mover = registry.Get<Component::PathMoverComponent>(cart);
    const auto& transform = registry.Get<Component::TransformComponent>(cart);
    const size_t last = mover.spline.points.Size() - 1;
    const glm::quat anchor = transform.rotation * glm::inverse(mover.pointSettings[last].rotation);
    glm::vec3 velocity = anchor * ((mover.spline.points[last].pos - mover.spline.points[last - 1].pos) * mover.pointSettings[last].speed);
    const float speed = glm::length(velocity);
    if (speed > 1e-4f) { velocity += velocity / speed * lift.releaseBoost; }

    // Switched in place so the cart keeps moving the frame it lets go; a rebuild would hold it still until the new body exists
    registry.Remove<Component::PathMoverRuntime, Component::MovingKinematicFlag, Component::DirtyKinematicPhysicsTransformRequest>(cart);
    registry.Set<Component::PhysicsMotionOverrideRuntime>(cart, Component::PhysicsMotionOverrideRuntime{.motionType = Component::PhysicsMotionType::Dynamic});
    runtime.releaseVelocity = velocity;
    if (const auto* body = Component::FindBody(registry, cart)) {
        registry.Service<Physics::PhysicsWorld>().MakeDynamic(body->bodyID, velocity);
        registry.Set<Component::DynamicPhysicsBodyRuntime>(cart,transform.translation, transform.rotation, transform.translation, transform.rotation);
        runtime.bVelocityApplied = true;
    }
    else {
        registry.RunExclusive<&ApplyRequestRebuild>(cart);
        runtime.bVelocityApplied = false;
    }
    runtime.fallTime = 0.0f;
    runtime.phase = Component::CaneCartPhase::Falling;
}

static void Recycle(Engine::SystemRegistry& registry, entt::entity cart, Component::CaneCartRuntime& runtime)
{
    registry.Remove<Component::DissolvedFlag, Component::PathMoverRuntime, Component::SetVelocityRequest, Component::PhysicsMotionOverrideRuntime>(cart);
    Component::TransformComponent transform = registry.Get<Component::TransformComponent>(cart);
    transform.translation = runtime.parkTranslation;
    transform.rotation = runtime.parkRotation;
    transform.scale = runtime.parkScale;
    registry.Set<Component::TransformComponent>(cart, transform);
    registry.Set<Component::DirtyTransformRequest>(cart);
    registry.RunExclusive<&ApplyResume>(cart);
    runtime.phase = Component::CaneCartPhase::Idle;
}

void UpdateCaneLifts(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    if (registry.View<Component::CaneLiftComponent>().size() == 0) { return; }

    CaptureCarts(registry);
    const float dt = state->timeFrame->deltaTime;

    auto carts = registry.View<Component::CaneCartComponent, Engine::Mut<Component::CaneCartRuntime>, Component::TransformComponent>();
    for (const auto& [cart, link, runtime, transform] : carts.each()) {
        if (registry.Has<Component::DissolvedFlag>(cart)) {
            Recycle(registry, cart, runtime);
            continue;
        }
        const entt::entity liftEntity = link.lift.Get(state, registry);
        const auto* lift = registry.Valid(liftEntity) ? registry.TryGet<Component::CaneLiftComponent>(liftEntity) : nullptr;
        if (!lift) { continue; }

        if (runtime.phase == Component::CaneCartPhase::Lifting) {
            const auto* mover = registry.TryGet<Component::PathMoverComponent>(cart);
            const auto* run = registry.TryGet<Component::PathMoverRuntime>(cart);
            if (mover && run && mover->spline.points.Size() >= 2 && run->currentSegment == static_cast<int32_t>(mover->spline.points.Size()) - 1) {
                Release(ctx, registry, cart, runtime, *lift);
            }
        }
        else if (runtime.phase == Component::CaneCartPhase::Falling) {
            runtime.fallTime += dt;
            if (!runtime.bVelocityApplied && registry.Has<Component::DynamicPhysicsBodyRuntime>(cart)) {
                registry.Set<Component::SetVelocityRequest>(cart, Component::SetVelocityRequest{.linearVelocity = runtime.releaseVelocity});
                runtime.bVelocityApplied = true;
            }
            if (registry.Has<Component::DissolvingRuntime>(cart)) {
                runtime.phase = Component::CaneCartPhase::Eaten;
            }
            else if (runtime.fallTime > lift->releaseTimeout || transform.translation.y < lift->killHeight) {
                StartDissolving(cart, LOST_SINK_DEPTH, LOST_DISSOLVE_SECONDS, LOST_TILT_DEGREES, registry);
                runtime.phase = Component::CaneCartPhase::Eaten;
            }
        }
    }

    for (const auto& [liftEntity, lift] : registry.View<Component::CaneLiftComponent>().each()) {
        Component::CaneLiftRuntime* existing = registry.TryGetMut<Component::CaneLiftRuntime>(liftEntity);
        Component::CaneLiftRuntime added{.timer = lift.startDelay};
        Component::CaneLiftRuntime& liftRun = existing ? *existing : added;
        liftRun.timer -= dt * MachineTimeScale(registry, liftEntity);
        while (liftRun.timer <= 0.0f) {
            const float carry = -liftRun.timer;
            liftRun.timer += lift.interval;
            for (const auto& [cart, link, runtime, transform] : carts.each()) {
                if (runtime.phase != Component::CaneCartPhase::Idle || link.lift.Get(state, registry) != liftEntity) { continue; }
                ClipOn(registry, cart, runtime, carry);
                break;
            }
        }
        if (!existing) { registry.Set<Component::CaneLiftRuntime>(liftEntity, added); }
    }
}
} // Ballance
