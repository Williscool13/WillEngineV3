//
// Created by William on 2026-11-05.
//

#include "launcher_systems.h"

#include <tracy/Tracy.hpp>

#include "core/containers/arena_fixed_vector.h"
#include "core/time/time_frame.h"
#include "core/types/aabb.h"
#include "core/types/math.h"
#include "engine/engine_api.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/physics_components.h"
#include "engine/include/engine_context.h"
#include "engine/systems/physics_system.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/state.h"
#include "game/ballance/launcher/launcher_component.h"
#include "physics/physics_world.h"

namespace Ballance
{
static constexpr float BALL_RADIUS = 0.5f;
/** How far above resting on the face the ball can be and still count as sitting on it. */
static constexpr float SIT_MARGIN = 0.15f;
/** How far above the face a body's centre can be and still be thrown when the piston fires. */
static constexpr float BODY_REACH = 1.5f;

struct Ball
{
    entt::entity entity{entt::null};
    Physics::BodyHandle body;
    Vec3 position{0.0f};
};

static Ball FindBall(Engine::EngineContext* ctx, Engine::SystemRegistry& registry)
{
    const PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    const auto* body = character ? Component::FindBody(registry, character->GetEntity()) : nullptr;
    if (!body) { return {}; }
    return {character->GetEntity(), body->bodyID, registry.Service<Physics::PhysicsWorld>().GetCenterOfMassPosition(body->bodyID)};
}

static Vec3 ToLocal(const Mat4& toWorld, const Vec3& point)
{
    return Vec3(glm::inverse(toWorld) * Vec4(point, 1.0f));
}

static bool InBox(const Mat4& toWorld, const Vec3& point, const Vec3& halfExtents)
{
    return glm::all(glm::lessThanEqual(glm::abs(ToLocal(toWorld, point)), halfExtents));
}

/** Whether a local point is over the face's footprint and between 0 and `above` over its top. */
static bool OverFace(const Vec3& local, const AABB& face, float above)
{
    return local.x >= face.min.x && local.x <= face.max.x && local.z >= face.min.z && local.z <= face.max.z && local.y >= face.max.y && local.y <= face.max.y + above;
}

static void SetMoved(Engine::SystemRegistry& registry, entt::entity entity, const Component::TransformComponent& transform)
{
    registry.Set<Component::TransformComponent>(entity, transform);
    registry.Set<Component::DirtyTransformRequest>(entity);
    registry.Set<Component::SaveTransformFlag>(entity);
}

/** Moves an entity `distance` along its own +Y. */
static void Slide(Engine::SystemRegistry& registry, entt::entity entity, float distance)
{
    const auto* current = distance != 0.0f ? registry.TryGet<Component::TransformComponent>(entity) : nullptr;
    if (!current) { return; }
    Component::TransformComponent transform = *current;
    transform.translation += transform.rotation * Vec3(0.0f, distance, 0.0f);
    SetMoved(registry, entity, transform);
}

template<typename Runtime, typename Phase>
static void Enter(Runtime& run, Phase phase)
{
    run.phase = phase;
    run.phaseTime = 0.0f;
}

static void UpdateTurrets(Engine::EngineState* state, Engine::SystemRegistry& registry, const Ball& ball, float dt)
{
    if (ball.entity == entt::null) { return; }
    for (const auto& [turretEntity, turret] : registry.View<Component::TurretComponent>().each()) {
        float direction = 0.0f;
        for (const auto& [zoneEntity, zone, world] : registry.View<Component::TurretZoneComponent, Component::WorldTransformRuntime>().each()) {
            if (zone.turret.Get(state, registry) == turretEntity && InBox(Component::GetMatrix(world), ball.position, zone.halfExtents)) { direction += zone.direction; }
        }
        direction = glm::clamp(direction, -1.0f, 1.0f);
        const auto* current = direction != 0.0f ? registry.TryGet<Component::TransformComponent>(turretEntity) : nullptr;
        if (!current) { continue; }
        Component::TransformComponent transform = *current;
        transform.rotation = glm::angleAxis(glm::radians(turret.yawSpeedDegrees * direction * dt), Vec3(0.0f, 1.0f, 0.0f)) * transform.rotation;
        SetMoved(registry, turretEntity, transform);
    }
}

static void Launch(Engine::SystemRegistry& registry, entt::entity entity, Physics::BodyHandle body, const Mat4& headToWorld, const Component::PistonComponent& piston)
{
    if (glm::length(piston.launchDirection) <= 1e-4f) { return; }
    const Vec3 axis = glm::normalize(Vec3(headToWorld * Vec4(piston.launchDirection, 0.0f)));
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    const Vec3 velocity = physics.GetLinearVelocity(body);
    registry.Set<Component::SetVelocityRequest>(entity, Component::SetVelocityRequest{
        .linearVelocity = axis * piston.launchSpeed + (velocity - axis * glm::dot(velocity, axis)) * piston.lateralKeep,
        .angularVelocity = physics.GetAngularVelocity(body),
    });
}

/** Throws every dynamic body other than the ball whose centre is over the face. */
static void LaunchBodies(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Mat4& toWorld, const AABB& face, const Component::PistonComponent& piston, entt::entity ball)
{
    AABB reach = face;
    reach.min.y = face.max.y;
    reach.max.y = face.max.y + BODY_REACH;
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    for (const entt::entity entity : Engine::QueryEntitiesInBox(ctx, state, registry, reach.Transformed(toWorld))) {
        const auto* desc = entity != ball ? registry.TryGet<Component::PhysicsBodyDesc>(entity) : nullptr;
        const auto* body = desc && Component::EffectiveMotionType(registry, entity, *desc) == Component::PhysicsMotionType::Dynamic ? Component::FindBody(registry, entity) : nullptr;
        if (body && OverFace(ToLocal(toWorld, physics.GetWorldBounds(body->bodyID).Center()), face, BODY_REACH)) { Launch(registry, entity, body->bodyID, toWorld, piston); }
    }
}

/** Whether the ball started touching the head this frame; unless `bTouchSides`, only from above the face. */
static bool Touched(Engine::EngineState* state, entt::entity head, const Mat4& toWorld, const AABB& face, bool bTouchSides, const Ball& ball)
{
    if (ball.entity == entt::null) { return false; }
    for (const auto& event : state->physics.resolvedAddedEvents) {
        const bool bHit = (event.e1 == head && event.e2 == ball.entity) || (event.e2 == head && event.e1 == ball.entity);
        if (bHit && (bTouchSides || OverFace(ToLocal(toWorld, ball.position), face, BODY_REACH))) { return true; }
    }
    return false;
}

static void UpdatePiston(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Component::PistonComponent& piston, Component::PistonRuntime& run, const Ball& ball, float dt)
{
    const entt::entity head = piston.head.Get(state, registry);
    const auto* headBody = Component::FindBody(registry, head);
    if (!headBody) { return; }

    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    const Mat4 toWorld = physics.GetCenterOfMassTransform(headBody->bodyID);
    const AABB face = physics.GetLocalBounds(headBody->bodyID);
    const bool bBall = ball.entity != entt::null;
    const Vec3 local = bBall ? ToLocal(toWorld, ball.position) : Vec3(0.0f);

    const float previous = run.extended;
    run.phaseTime += dt;
    bool bFire = false;
    switch (run.phase) {
        case Component::PistonPhase::Retracted:
            switch (piston.trigger) {
                case Component::PistonTrigger::Charge:
                    run.timer = bBall && OverFace(local, face, BALL_RADIUS + SIT_MARGIN) ? run.timer + dt : 0.0f;
                    bFire = run.timer >= piston.chargeTime;
                    if (bFire) { run.timer = 0.0f; }
                    break;
                case Component::PistonTrigger::Touch:
                    bFire = Touched(state, head, toWorld, face, piston.bTouchSides, ball);
                    break;
                case Component::PistonTrigger::Timer:
                    run.timer -= dt;
                    bFire = run.timer <= 0.0f;
                    if (bFire) { run.timer = glm::max(run.timer + piston.period, 0.0f); }
                    break;
            }
            if (bFire) {
                LaunchBodies(ctx, state, registry, toWorld, face, piston, ball.entity);
                Enter(run, Component::PistonPhase::Extending);
            }
            break;
        case Component::PistonPhase::Extending:
            if (!run.bLaunched && bBall && OverFace(local, face, BALL_RADIUS + piston.stroke - run.extended + SIT_MARGIN)) {
                Launch(registry, ball.entity, ball.body, toWorld, piston);
                run.bLaunched = true;
            }
            run.extended = glm::min(piston.stroke, run.extended + piston.extendSpeed * dt);
            if (run.extended >= piston.stroke) { Enter(run, Component::PistonPhase::Holding); }
            break;
        case Component::PistonPhase::Holding:
            if (run.phaseTime >= piston.holdTime) { Enter(run, Component::PistonPhase::Retracting); }
            break;
        case Component::PistonPhase::Retracting:
            run.extended = glm::max(0.0f, run.extended - piston.retractSpeed * dt);
            if (run.extended <= 0.0f) {
                run.bLaunched = false;
                Enter(run, Component::PistonPhase::Retracted);
            }
            break;
    }
    Slide(registry, head, run.extended - previous);
}

static void Shoot(Engine::SystemRegistry& registry, const Ball& ball, entt::entity muzzle, float speed)
{
    const auto* exit = registry.TryGet<Component::WorldTransformRuntime>(muzzle);
    const auto* current = registry.TryGet<Component::TransformComponent>(ball.entity);
    if (!exit || !current) { return; }
    Component::TransformComponent transform = *current;
    transform.translation = exit->translation;
    registry.Set<Component::TransformComponent>(ball.entity, transform);
    registry.Set<Component::TeleportPhysicsTransformRequest>(ball.entity);
    registry.Set<Component::SetVelocityRequest>(ball.entity, Component::SetVelocityRequest{.linearVelocity = exit->rotation * Vec3(0.0f, speed, 0.0f)});
}

static void UpdateCannon(Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Component::CannonComponent& cannon, Component::CannonRuntime& run, const Ball& ball, float dt)
{
    const auto* world = registry.TryGet<Component::WorldTransformRuntime>(entity);
    if (!world) { return; }
    const bool bLoaded = ball.entity != entt::null && InBox(Component::GetMatrix(*world), ball.position, cannon.chamberHalfExtents);

    const float previous = run.doorClosed;
    run.phaseTime += dt;
    switch (run.phase) {
        case Component::CannonPhase::Open:
            if (bLoaded) { Enter(run, Component::CannonPhase::Closing); }
            break;
        case Component::CannonPhase::Closing:
            run.doorClosed = glm::min(cannon.doorTravel, run.doorClosed + cannon.doorSpeed * dt);
            if (run.doorClosed >= cannon.doorTravel) { Enter(run, Component::CannonPhase::Loaded); }
            break;
        case Component::CannonPhase::Loaded:
            if (run.phaseTime < cannon.fireDelay) { break; }
            if (bLoaded) { Shoot(registry, ball, cannon.muzzle.Get(state, registry), cannon.launchSpeed); }
            Enter(run, bLoaded ? Component::CannonPhase::Fired : Component::CannonPhase::Opening);
            break;
        case Component::CannonPhase::Fired:
            if (run.phaseTime >= cannon.reopenDelay) { Enter(run, Component::CannonPhase::Opening); }
            break;
        case Component::CannonPhase::Opening:
            run.doorClosed = glm::max(0.0f, run.doorClosed - cannon.doorSpeed * dt);
            if (run.doorClosed <= 0.0f) { Enter(run, Component::CannonPhase::Open); }
            break;
    }
    Slide(registry, cannon.door.Get(state, registry), previous - run.doorClosed);
}

void UpdateLaunchers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    const float dt = state->timeFrame->deltaTime;
    const Ball ball = FindBall(ctx, registry);
    UpdateTurrets(state, registry, ball, dt);
    for (const auto& [entity, piston] : registry.View<Component::PistonComponent>().each()) {
        Component::PistonRuntime* existing = registry.TryGetMut<Component::PistonRuntime>(entity);
        Component::PistonRuntime added{.timer = piston.trigger == Component::PistonTrigger::Timer ? piston.startDelay : 0.0f};
        UpdatePiston(ctx, state, registry, piston, existing ? *existing : added, ball, dt);
        if (!existing) { registry.Set<Component::PistonRuntime>(entity, added); }
    }
    for (const auto& [entity, cannon] : registry.View<Component::CannonComponent>().each()) {
        Component::CannonRuntime* existing = registry.TryGetMut<Component::CannonRuntime>(entity);
        Component::CannonRuntime added{};
        UpdateCannon(state, registry, entity, cannon, existing ? *existing : added, ball, dt);
        if (!existing) { registry.Set<Component::CannonRuntime>(entity, added); }
    }
}
} // Ballance
