//
// Created by William on 2026-03-21.
//

#include "physics_character.h"

#include <cmath>

#include "engine/include/engine_context.h"
#include "engine/asset_manager.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/physics_components.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_body_desc.h"
#include "core/types/math.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/player/ball_control_component.h"
#include "game/logging/game_log.h"
#include "engine/systems/scene_system.h"
#include "physics/physics_config.h"
#include "physics/physics_world.h"

namespace Ballance
{
static constexpr float ROLLING_INERTIA = 1.4f;
static constexpr float SOLID_SPHERE_INERTIA = 0.4f;
static constexpr float GROUND_NORMAL_MIN_Y = 0.5f;
static constexpr float JUMP_LOCKOUT = 0.15f;

void PhysicsCharacter::Initialize(Engine::EngineState* gameState, Engine::EngineContext* ctx, glm::vec3 spawnPosition, Engine::SystemRegistry& registry)
{
    engineState = gameState;
    physicsWorld = &registry.Service<Physics::PhysicsWorld>();

    constexpr StringID WOODEN_BALL_PREFAB_ID{4933586796549546436};
    entity = Engine::SpawnPrefab(ctx, engineState, registry, WOODEN_BALL_PREFAB_ID);
    assert(entity != entt::null && "Failed to spawn player character prefab.");

    registry.Add<Component::DoNotSerializeTag>(entity);
    registry.Add<Component::DoNotRuntimeSaveTag>(entity);

    auto& transform = registry.GetMut<Component::TransformComponent>(entity);
    transform.translation = spawnPosition;
    registry.Set<Component::DirtyTransformRequest>(entity);
}

void PhysicsCharacter::Update(float deltaTime, const glm::vec3& moveInput, bool jumpRequested, const Physics::PhysicsWorld* inPhysicsWorld, Engine::SystemRegistry& registry)
{
    auto* physicsBody = registry.TryGet<Component::PhysicsBodyRuntime>(entity);
    if (!physicsBody) return;
    const auto bodyId = physicsBody->bodyID;

    const auto& body = registry.Get<Component::PhysicsBodyDesc>(entity);
    if (!body.shapes.IsEmpty()) {
        if (const auto* sphere = std::get_if<Component::SphereShape>(&body.shapes[0].geometry)) {
            sphereRadius = sphere->radius * body.shapes[0].bakedScale.x;
        }
    }
    const Component::BallControlComponent* found = registry.TryGet<Component::BallControlComponent>(entity);
    const Component::BallControlComponent control = found ? *found : Component::BallControlComponent{};

    if (engineState->physics.stepCount != lastStepCount) {
        lastStepCount = engineState->physics.stepCount;
        contactSupport = CheckContactSupport(registry);
    }
    jumpLockout = glm::max(0.0f, jumpLockout - deltaTime);
    grounded = jumpLockout <= 0.0f && (contactSupport || CheckGrounded(inPhysicsWorld, registry));
    const bool bHooked = grapple.point != entt::null;
    if (jumpRequested && bHooked) {
        grapple.bPressQueued = true;
        jumpRequested = false;
    }
    if (grounded || (grapple.bWasHooked && !bHooked)) {
        airJumpsLeft = airJumpsUnlocked;
    }
    grapple.bWasHooked = bHooked;
    if (grounded) {
        coyoteTimer = control.coyoteTime;
    }
    else {
        coyoteTimer = glm::max(0.0f, coyoteTimer - deltaTime);
    }
    jumpBufferTimer = jumpRequested ? control.jumpBuffer : glm::max(0.0f, jumpBufferTimer - deltaTime);

    if (!grounded && control.airSpinMatch > 0.0f) {
        const Vec3 rolling = glm::cross(Vec3(0.0f, 1.0f, 0.0f), inPhysicsWorld->GetLinearVelocity(bodyId)) / sphereRadius;
        const Vec3 change = (rolling - inPhysicsWorld->GetAngularVelocity(bodyId)) * (1.0f - std::exp(-control.airSpinMatch * deltaTime));
        inPhysicsWorld->AddTorque(bodyId, change * (SOLID_SPHERE_INERTIA * body.mass * sphereRadius * sphereRadius / Physics::PHYSICS_TIMESTEP));
    }

    if (glm::length(moveInput) > 0.001f) {
        const Vec3 up(0.0f, 1.0f, 0.0f);
        const Vec3 angularVelocity = inPhysicsWorld->GetAngularVelocity(bodyId);
        const Vec3 torqueAxis = glm::cross(up, moveInput);
        const float spinAlong = glm::dot(angularVelocity, torqueAxis);
        float torqueScale = 1.0f;
        if (spinAlong < 0.0f) {
            torqueScale = control.counterSteer;
        }
        else {
            const float maxSpin = control.maxRollSpeed / sphereRadius;
            const float capFrom = maxSpin * control.capStart;
            if (spinAlong > capFrom) {
                torqueScale = glm::max(0.0f, 1.0f - (spinAlong - capFrom) / glm::max(maxSpin - capFrom, 0.001f));
            }
        }
        const float rollTorque = control.rollAcceleration * ROLLING_INERTIA * body.mass * sphereRadius * deltaTime / Physics::PHYSICS_TIMESTEP;
        inPhysicsWorld->AddTorque(bodyId, torqueAxis * (rollTorque * torqueScale));

        if (!grounded) {
            const Vec3 velocity = inPhysicsWorld->GetLinearVelocity(bodyId);
            const Vec3 horizontal(velocity.x, 0.0f, velocity.z);
            const float speed = glm::length(horizontal);
            const Vec3 forward = speed > 0.1f ? horizontal / speed : moveInput;
            const float inputAlong = glm::dot(moveInput, forward);
            const Vec3 along = forward * inputAlong;
            Vec3 acceleration = (moveInput - along) * control.airSteer;
            if (inputAlong < 0.0f) {
                acceleration += along * control.airBrake;
            }
            else {
                const Vec3 spinVelocity = glm::cross(angularVelocity, up) * sphereRadius;
                const float spinStrength = glm::clamp(glm::dot(spinVelocity, forward) / control.airFullSpinSpeed, 0.0f, 1.0f);
                acceleration += along * (control.airPush * spinStrength);
            }
            inPhysicsWorld->AddImpulse(bodyId, acceleration * (body.mass * deltaTime));
        }
    }

    if (jumpBufferTimer > 0.0f) {
        const float verticalSpeed = inPhysicsWorld->GetLinearVelocity(bodyId).y;
        const bool bSupported = (grounded && verticalSpeed < control.jumpSpeed) || (coyoteTimer > 0.0f && verticalSpeed < control.jumpSpeed * 0.5f);
        const bool bAirJump = !bSupported && jumpRequested && airJumpsLeft > 0 && !bHooked;
        if (bSupported || bAirJump) {
            if (bAirJump) { --airJumpsLeft; }
            const Vec3 velocity = inPhysicsWorld->GetLinearVelocity(bodyId);
            const Vec3 horizontal(velocity.x, 0.0f, velocity.z);
            const float jumped = glm::max(verticalSpeed, 0.0f) + control.jumpSpeed;
            if (bAirJump && control.airJumpRedirect > 0.0f && glm::length(moveInput) > 0.001f && glm::length(horizontal) > 0.1f) {
                const Vec3 up(0.0f, 1.0f, 0.0f);
                const auto turnTowardsInput = [&](const Vec3& direction) {
                    const float angle = std::atan2(glm::cross(direction, moveInput).y, glm::dot(direction, moveInput));
                    return glm::angleAxis(angle * control.airJumpRedirect, up);
                };
                const Vec3 turned = turnTowardsInput(horizontal) * horizontal;
                const Vec3 angularVelocity = inPhysicsWorld->GetAngularVelocity(bodyId);
                const Vec3 rolling = glm::cross(angularVelocity, up);
                const Vec3 spin = glm::dot(rolling, rolling) > 0.0001f ? turnTowardsInput(rolling) * angularVelocity : angularVelocity;
                registry.Set<Component::SetVelocityRequest>(entity, Component::SetVelocityRequest{.linearVelocity = Vec3(turned.x, jumped, turned.z), .angularVelocity = spin});
            }
            else {
                inPhysicsWorld->AddImpulse(bodyId, Vec3(0.0f, (jumped - verticalSpeed) * body.mass, 0.0f));
            }
            jumpBufferTimer = 0.0f;
            coyoteTimer = 0.0f;
            jumpLockout = JUMP_LOCKOUT;
            grounded = false;
        }
    }
}

bool PhysicsCharacter::CheckContactSupport(Engine::SystemRegistry& registry) const
{
    const auto supports = [&](const auto& events) {
        for (const auto& event : events) {
            const bool bFirst = event.e1 == entity;
            if (!bFirst && event.e2 != entity) { continue; }
            const auto* other = registry.TryGet<Component::PhysicsBodyDesc>(bFirst ? event.e2 : event.e1);
            if (other && other->bIsSensor) { continue; }
            if ((bFirst ? -event.worldNormal.y : event.worldNormal.y) >= GROUND_NORMAL_MIN_Y) { return true; }
        }
        return false;
    };
    return supports(engineState->physics.resolvedAddedEvents) || supports(engineState->physics.resolvedPersistedEvents);
}

void PhysicsCharacter::Shutdown(const Physics::PhysicsWorld* inPhysicsWorld, Engine::SystemRegistry& registry)
{
    if (engineState && registry.Valid(entity)) {
        registry.Destroy(entity);
    }
    entity = entt::null;
    engineState = nullptr;
    physicsWorld = nullptr;
}

glm::vec3 PhysicsCharacter::GetPosition(Engine::SystemRegistry& registry) const
{
    if (!engineState || !registry.Valid(entity)) return {};
    return registry.Get<Component::TransformComponent>(entity).translation;
}

glm::vec3 PhysicsCharacter::GetInterpolatedPosition(Engine::SystemRegistry& registry) const
{
    if (!engineState || !registry.Valid(entity)) return {};
    auto* dynamic = registry.TryGet<Component::DynamicPhysicsBodyRuntime>(entity);
    if (!dynamic) return GetPosition(registry);
    glm::vec3 position;
    glm::quat rotation;
    Engine::Component::InterpolatedPose(*dynamic, engineState->physics.interpolationAlpha, position, rotation);
    return position;
}

glm::vec3 PhysicsCharacter::GetLinearVelocity(Engine::SystemRegistry& registry) const
{
    if (!physicsWorld) return {};
    auto* physicsBody = registry.TryGet<Component::PhysicsBodyRuntime>(entity);
    if (!physicsBody) return {};
    return physicsWorld->GetLinearVelocity(physicsBody->bodyID);
}

bool PhysicsCharacter::IsGrounded() const
{
    return grounded;
}

bool PhysicsCharacter::CheckGrounded(const Physics::PhysicsWorld* inPhysicsWorld, Engine::SystemRegistry& registry) const
{
    auto* physicsBody = registry.TryGet<Component::PhysicsBodyRuntime>(entity);
    if (!physicsBody) return false;

    // Cast ray downward from center of sphere, slightly past the bottom
    Physics::CastHit hit;
    const Vec3 bodyPos = inPhysicsWorld->GetPosition(physicsBody->bodyID);
    return inPhysicsWorld->CastRay(bodyPos, Vec3(0.0f, -(sphereRadius + 0.15f), 0.0f), hit, physicsBody->bodyID);
}
} // Ballance
