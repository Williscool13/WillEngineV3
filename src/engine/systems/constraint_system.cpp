//
// Created by William on 2026-11-09.
//

#include "constraint_system.h"

#include <cfloat>
#include <glm/gtc/quaternion.hpp>
#include <tracy/Tracy.hpp>

#include "core/containers/arena_fixed_vector.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/components/core_components.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/physics/constraint_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/physics_components.h"
#include "engine/components/physics/rope_component.h"
#include "physics/physics_world.h"

namespace Engine
{
static constexpr float SLIDER_FREEZE_SLOP = 0.01f;

struct Pose
{
    glm::vec3 translation{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

static Pose PoseOf(const SystemRegistry& registry, entt::entity entity)
{
    if (entity == entt::null) { return {}; }
    const Transform world = Component::ComputeWorldTransform(registry, entity);
    return {world.translation, world.rotation};
}

static float PathLength(const Component::RopeComponent* rope, const Pose& frame, const glm::vec3& anchorB)
{
    if (!rope) { return glm::length(anchorB - frame.translation); }
    float length = 0.0f;
    glm::vec3 previous = frame.translation;
    for (const glm::vec3& local : rope->initialPath) {
        const glm::vec3 point = frame.translation + frame.rotation * local;
        length += glm::length(point - previous);
        previous = point;
    }
    return length + glm::length(anchorB - previous);
}

static void BuildFrame(const Component::ConstraintComponent& constraint, const Component::RopeComponent* rope, Component::ConstraintRuntime& runtime, const Pose& frame, const Pose& poseA,
                       const Pose& poseB)
{
    if (constraint.type == Physics::ConstraintType::Pulley) {
        runtime.pointA = constraint.pulleyBodyPointA;
        runtime.pointB = constraint.pulleyBodyPointB;
        runtime.pulleyFixedA = frame.translation + frame.rotation * constraint.pulleyFixedA;
        runtime.pulleyFixedB = frame.translation + frame.rotation * constraint.pulleyFixedB;
    }
    else {
        const glm::vec3 anchorB = constraint.type == Physics::ConstraintType::Distance ? frame.translation + frame.rotation * constraint.distanceEnd : frame.translation;
        const glm::quat inverseA = glm::inverse(poseA.rotation);
        const glm::quat inverseB = glm::inverse(poseB.rotation);
        runtime.pointA = inverseA * (frame.translation - poseA.translation);
        runtime.rotationA = inverseA * frame.rotation;
        runtime.pointB = inverseB * (anchorB - poseB.translation);
        runtime.rotationB = inverseB * frame.rotation;
        runtime.distanceMax = constraint.distanceMax >= 0.0f ? constraint.distanceMax : PathLength(rope, frame, anchorB);
    }
    runtime.bHasFrame = true;
}

static Physics::ConstraintDesc MakeDesc(const Component::ConstraintComponent& constraint, const Component::ConstraintRuntime& runtime, const Pose& poseA, const Pose& poseB)
{
    Physics::ConstraintDesc desc{};
    desc.type = constraint.type;
    desc.bodyA = runtime.bodyA;
    desc.bodyB = runtime.bodyB;
    const glm::quat frameRotation = poseA.rotation * runtime.rotationA;
    desc.point = poseA.translation + poseA.rotation * runtime.pointA;
    desc.axis = frameRotation * glm::vec3(0.0f, 1.0f, 0.0f);
    desc.normal = frameRotation * glm::vec3(1.0f, 0.0f, 0.0f);
    desc.bLimits = constraint.bLimits;
    const bool bHinge = constraint.type == Physics::ConstraintType::Hinge;
    desc.limitMin = bHinge ? glm::radians(constraint.limitMin) : constraint.limitMin;
    desc.limitMax = bHinge ? glm::radians(constraint.limitMax) : constraint.limitMax;
    desc.motorFrequency = constraint.motorFrequency;
    desc.motorDamping = constraint.motorDamping;
    desc.motorTarget = bHinge ? glm::radians(constraint.motorTarget) : constraint.motorTarget;
    desc.pulleyBodyPointA = poseA.translation + poseA.rotation * runtime.pointA;
    desc.pulleyBodyPointB = poseB.translation + poseB.rotation * runtime.pointB;
    desc.pulleyFixedA = runtime.pulleyFixedA;
    desc.pulleyFixedB = runtime.pulleyFixedB;
    desc.pulleyRatio = constraint.pulleyRatio;
    desc.pulleyMinLength = constraint.pulleyMinLength;
    desc.pulleyMaxLength = constraint.pulleyMaxLength;
    desc.distancePointB = poseB.translation + poseB.rotation * runtime.pointB;
    desc.distanceMin = glm::min(constraint.distanceMin, runtime.distanceMax);
    desc.distanceMax = runtime.distanceMax;
    return desc;
}

static bool IsWorldHold(const SystemRegistry& registry, const Component::ConstraintComponent& constraint, const Component::ConstraintRuntime& runtime)
{
    if (constraint.type != Physics::ConstraintType::Fixed || runtime.endB.stableId.IsValid() || runtime.entityA == entt::null) { return false; }
    const auto* desc = registry.TryGet<Component::PhysicsBodyDesc>(runtime.entityA);
    return desc && desc->motionType == Component::PhysicsMotionType::Dynamic;
}

static void Hold(SystemRegistry& registry, const Physics::PhysicsWorld& physics, entt::entity entity, Physics::BodyHandle body)
{
    registry.Set<Component::PhysicsMotionOverrideRuntime>(entity, Component::PhysicsMotionOverrideRuntime{.motionType = Component::PhysicsMotionType::Kinematic});
    registry.Remove<Component::DynamicPhysicsBodyRuntime>(entity);
    physics.MakeKinematic(body);
}

static void ReleaseHold(SystemRegistry& registry, const Physics::PhysicsWorld& physics, entt::entity entity)
{
    if (!registry.Valid(entity)) { return; }
    registry.Remove<Component::PhysicsMotionOverrideRuntime>(entity);
    const auto* body = Component::FindBody(registry, entity);
    if (!body) { return; }
    physics.MakeDynamic(body->bodyID, physics.GetLinearVelocity(body->bodyID));
    if (!registry.Has<Component::DynamicPhysicsBodyRuntime>(entity)) {
        const Pose pose = PoseOf(registry, entity);
        registry.Set<Component::DynamicPhysicsBodyRuntime>(entity, pose.translation, pose.rotation, pose.translation, pose.rotation);
    }
}

static float SliderTravel(const Component::ConstraintRuntime& runtime, const Pose& poseA, const Pose& poseB)
{
    const glm::vec3 onA = poseA.translation + poseA.rotation * runtime.pointA;
    const glm::vec3 onB = poseB.translation + poseB.rotation * runtime.pointB;
    return glm::dot(onA - onB, poseB.rotation * runtime.rotationB * glm::vec3(0.0f, 1.0f, 0.0f));
}

void UpdateConstraints(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    ZoneScoped;
    auto pending = registry.View<Component::ConstraintComponent>(entt::exclude<Component::ConstraintRuntime>);
    if (pending.size_hint() > 0) {
        auto added = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), pending.size_hint());
        for (const entt::entity entity : pending) { added.PushBack(entity); }
        for (const entt::entity entity : added) { registry.Add<Component::ConstraintRuntime>(entity, Component::ConstraintRuntime{}); }
    }

    Physics::PhysicsWorld& physics = registry.ServiceMut<Physics::PhysicsWorld>();
    auto releases = registry.View<Component::ConstraintReleaseRequest, Component::ConstraintRuntime>();
    if (releases.size_hint() > 0) {
        auto due = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), releases.size_hint());
        for (const entt::entity entity : releases) { due.PushBack(entity); }
        for (const entt::entity entity : due) {
            auto& runtime = registry.GetMut<Component::ConstraintRuntime>(entity);
            const auto* constraint = registry.TryGet<Component::ConstraintComponent>(entity);
            if (constraint && !runtime.bReleased && IsWorldHold(registry, *constraint, runtime)) { ReleaseHold(registry, physics, runtime.entityA); }
            physics.DestroyConstraint(runtime.handle);
            runtime.handle = Physics::ConstraintHandle::INVALID;
            runtime.bReleased = true;
            registry.Remove<Component::ConstraintReleaseRequest>(entity);
        }
    }
    for (auto [entity, constraint, runtime] : registry.View<Component::ConstraintComponent, Engine::Mut<Component::ConstraintRuntime>>().each()) {
        if (runtime.bReleased && (runtime.bodyA.IsValid() || runtime.bodyB.IsValid())) { continue; }
        if (!runtime.bResolved) {
            const bool bSavedEnds = runtime.endA.stableId.IsValid();
            const EntityRef refA = bSavedEnds ? runtime.endA : constraint.bodyA;
            const EntityRef refB = bSavedEnds ? runtime.endB : constraint.bodyB;
            const entt::entity a = refA.Get(state, registry);
            const entt::entity b = refB.Get(state, registry);
            if (!runtime.bReleased && (a == entt::null || (refB.stableId.IsValid() && b == entt::null))) { continue; }
            runtime.endA = refA;
            runtime.endB = refB;
            runtime.entityA = a;
            runtime.entityB = b;
            runtime.bResolved = true;
        }

        const bool bGoneA = Component::IsEndGone(registry, runtime.endA, runtime.entityA);
        const bool bGoneB = Component::IsEndGone(registry, runtime.endB, runtime.entityB);
        if (bGoneA || bGoneB) {
            physics.DestroyConstraint(runtime.handle);
            runtime.handle = Physics::ConstraintHandle::INVALID;
            runtime.bReleased = true;
            if (!runtime.bHasFrame) { continue; }
        }

        const auto* bodyA = bGoneA ? nullptr : Component::FindBody(registry, runtime.entityA);
        const auto* bodyB = bGoneB || runtime.entityB == entt::null ? nullptr : Component::FindBody(registry, runtime.entityB);
        if ((!bGoneA && !bodyA) || (!bGoneB && runtime.entityB != entt::null && !bodyB)) {
            physics.DestroyConstraint(runtime.handle);
            continue;
        }
        const Physics::BodyHandle handleA = bodyA ? bodyA->bodyID : Physics::BodyHandle{};
        const Physics::BodyHandle handleB = bodyB ? bodyB->bodyID : Physics::BodyHandle{};
        if (constraint.bFreezeAtMin && constraint.bLimits && constraint.type == Physics::ConstraintType::Slider && runtime.bHasFrame && bodyA && physics.IsConstraintAlive(runtime.handle) &&
            SliderTravel(runtime, PoseOf(registry, runtime.entityA), bGoneB ? Pose{} : PoseOf(registry, runtime.entityB)) <= constraint.limitMin + SLIDER_FREEZE_SLOP) {
            physics.DestroyConstraint(runtime.handle);
            runtime.handle = Physics::ConstraintHandle::INVALID;
            runtime.bReleased = true;
            Hold(registry, physics, runtime.entityA, handleA);
            continue;
        }
        const bool bChain = constraint.type == Physics::ConstraintType::Distance && registry.Has<Component::RopeComponent>(entity);
        const bool bHold = !runtime.bReleased && IsWorldHold(registry, constraint, runtime);
        if ((bChain || bHold || physics.IsConstraintAlive(runtime.handle)) && handleA == runtime.bodyA && handleB == runtime.bodyB) { continue; }
        physics.DestroyConstraint(runtime.handle);

        const Pose poseA = bGoneA ? Pose{} : PoseOf(registry, runtime.entityA);
        const Pose poseB = bGoneB ? Pose{} : PoseOf(registry, runtime.entityB);
        if (!runtime.bHasFrame) {
            BuildFrame(constraint, bChain ? registry.TryGet<Component::RopeComponent>(entity) : nullptr, runtime, PoseOf(registry, entity), poseA, poseB);
        }
        runtime.bodyA = handleA;
        runtime.bodyB = handleB;
        if (bChain || runtime.bReleased) { continue; }
        if (bHold) {
            Hold(registry, physics, runtime.entityA, handleA);
            continue;
        }
        Physics::ConstraintDesc desc = MakeDesc(constraint, runtime, poseA, poseB);
        desc.bDebugDraw = !registry.Has<Component::RopeComponent>(entity);
        runtime.handle = physics.CreateConstraint(desc);
        if (!runtime.handle.IsValid()) { runtime.bReleased = true; }
    }
}

void MoveConstraintsToPieces(SystemRegistry& registry, entt::entity broken, Core::Span<const entt::entity> pieces)
{
    if (broken == entt::null || pieces.IsEmpty()) { return; }
    const Pose brokenPose = PoseOf(registry, broken);
    for (auto [entity, constraint, runtime] : registry.View<Component::ConstraintComponent, Engine::Mut<Component::ConstraintRuntime>>().each()) {
        if (constraint.reattach == Component::ConstraintReattach::None || !runtime.bResolved) { continue; }
        const bool bSideA = runtime.entityA == broken;
        if (!bSideA && runtime.entityB != broken) { continue; }
        if (constraint.reattach == (bSideA ? Component::ConstraintReattach::EndB : Component::ConstraintReattach::EndA)) { continue; }
        glm::vec3& point = bSideA ? runtime.pointA : runtime.pointB;
        glm::quat& rotation = bSideA ? runtime.rotationA : runtime.rotationB;
        const glm::vec3 anchor = runtime.bHasFrame ? brokenPose.translation + brokenPose.rotation * point : PoseOf(registry, entity).translation;

        entt::entity nearest = entt::null;
        Pose nearestPose{};
        float bestDistance = FLT_MAX;
        for (const entt::entity piece : pieces) {
            if (!registry.Valid(piece)) { continue; }
            const Pose pose = PoseOf(registry, piece);
            const glm::vec3 offset = pose.translation - anchor;
            const float distance = glm::dot(offset, offset);
            if (distance < bestDistance) {
                bestDistance = distance;
                nearest = piece;
                nearestPose = pose;
            }
        }
        if (nearest == entt::null) { continue; }

        if (runtime.bHasFrame) {
            const glm::quat inverse = glm::inverse(nearestPose.rotation);
            const glm::quat worldRotation = brokenPose.rotation * rotation;
            point = inverse * (anchor - nearestPose.translation);
            rotation = inverse * worldRotation;
        }
        (bSideA ? runtime.entityA : runtime.entityB) = nearest;
        if (const auto* stable = registry.TryGet<Component::StableIdComponent>(nearest)) { (bSideA ? runtime.endA : runtime.endB) = EntityRef{.stableId = stable->id}; }
    }
}
} // Engine
