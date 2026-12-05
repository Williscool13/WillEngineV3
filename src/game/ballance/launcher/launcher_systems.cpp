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
#include "game/ballance/power/power_systems.h"
#include "physics/physics_world.h"

namespace Ballance
{
/** How far above resting on the face the ball can be and still count as sitting on it. */
static constexpr float SIT_MARGIN = 0.15f;
/** How far above the face a body's centre can be and still be thrown when the piston fires. */
static constexpr float BODY_REACH = 1.5f;

struct Ball
{
    entt::entity entity{entt::null};
    Physics::BodyHandle body;
    Vec3 position{0.0f};
    float radius{0.5f};
};

static Ball FindBall(Engine::EngineContext* ctx, Engine::SystemRegistry& registry)
{
    const PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    const auto* body = character ? Component::FindBody(registry, character->GetEntity()) : nullptr;
    if (!body) { return {}; }
    return {character->GetEntity(), body->bodyID, registry.Service<Physics::PhysicsWorld>().GetCenterOfMassPosition(body->bodyID), character->GetRadius()};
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
        Component::TurretRuntime* existing = registry.TryGetMut<Component::TurretRuntime>(turretEntity);
        Component::TurretRuntime added{};
        Component::TurretRuntime& run = existing ? *existing : added;
        float yaw = run.yawDegrees + turret.yawSpeedDegrees * direction * dt;
        if (turret.bLimitYaw) { yaw = glm::clamp(yaw, turret.minYawDegrees, turret.maxYawDegrees); }
        const float step = yaw - run.yawDegrees;
        run.yawDegrees = yaw;
        if (!existing) { registry.Set<Component::TurretRuntime>(turretEntity, added); }
        if (step == 0.0f) { continue; }
        Component::TransformComponent transform = *current;
        transform.rotation = glm::angleAxis(glm::radians(step), Vec3(0.0f, 1.0f, 0.0f)) * transform.rotation;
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
    const auto hits = [&](const auto& events) {
        for (const auto& event : events) {
            if ((event.e1 == head && event.e2 == ball.entity) || (event.e2 == head && event.e1 == ball.entity)) { return true; }
        }
        return false;
    };
    const bool bAdded = hits(state->physics.resolvedAddedEvents);
    if (bAdded && bTouchSides) { return true; }
    return (bAdded || hits(state->physics.resolvedPersistedEvents)) && OverFace(ToLocal(toWorld, ball.position), face, BODY_REACH);
}

static void UpdatePiston(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Component::PistonComponent& piston, Component::PistonRuntime& run, const Ball& ball, bool bPowered, float dt)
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
            if (!bPowered) {
                if (piston.trigger == Component::PistonTrigger::Charge) { run.timer = 0.0f; }
                break;
            }
            switch (piston.trigger) {
                case Component::PistonTrigger::Charge:
                    run.timer = bBall && OverFace(local, face, ball.radius + SIT_MARGIN) ? run.timer + dt : 0.0f;
                    bFire = run.timer >= piston.chargeTime;
                    if (bFire) { run.timer = 0.0f; }
                    break;
                case Component::PistonTrigger::Touch:
                    bFire = Touched(state, head, toWorld, face, piston.bTouchSides, ball) || (bBall && OverFace(local, face, ball.radius + piston.touchReach));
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
            if (!run.bLaunched && bBall && OverFace(local, face, ball.radius + piston.stroke - run.extended + SIT_MARGIN)) {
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

static void Hold(Engine::SystemRegistry& registry, const Ball& ball, const Vec3& position)
{
    const auto* current = registry.TryGet<Component::TransformComponent>(ball.entity);
    if (!current) { return; }
    Component::TransformComponent transform = *current;
    transform.translation = position;
    registry.Set<Component::TransformComponent>(ball.entity, transform);
    registry.Set<Component::TeleportPhysicsTransformRequest>(ball.entity);
    registry.Set<Component::SetVelocityRequest>(ball.entity, Component::SetVelocityRequest{});
}

static void Pitch(Engine::SystemRegistry& registry, entt::entity entity, float degrees)
{
    const auto* current = degrees != 0.0f ? registry.TryGet<Component::TransformComponent>(entity) : nullptr;
    if (!current) { return; }
    Component::TransformComponent transform = *current;
    transform.rotation = transform.rotation * glm::angleAxis(glm::radians(-degrees), Vec3(0.0f, 0.0f, 1.0f));
    SetMoved(registry, entity, transform);
}

static float TiltToward(float tilt, float target, float step)
{
    return tilt < target ? glm::min(target, tilt + step) : glm::max(target, tilt - step);
}

static void UpdateCannon(Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Component::CannonComponent& cannon, Component::CannonRuntime& run, const Ball& ball, float dt,
                         bool bFresh)
{
    const auto* world = registry.TryGet<Component::WorldTransformRuntime>(entity);
    if (!world) { return; }
    if (const auto* aim = registry.TryGet<Component::CannonAimRequest>(entity)) {
        run.bAimed = true;
        run.aimTilt = aim->tilt;
        registry.Remove<Component::CannonAimRequest>(entity);
    }
    if (bFresh) {
        const Vec3 up = registry.Get<Component::TransformComponent>(entity).rotation * Vec3(0.0f, 1.0f, 0.0f);
        run.restTilt = glm::degrees(std::atan2(up.x, up.y));
        run.tilt = run.restTilt;
    }
    const float rest = run.bAimed ? run.aimTilt : run.restTilt;
    const float fire = run.bAimed ? run.aimTilt : cannon.tiltDegrees;
    const float step = cannon.tiltSpeed * dt;
    const bool bLoaded = ball.entity != entt::null && InBox(Component::GetMatrix(*world), ball.position, cannon.chamberHalfExtents);

    const float previous = run.tilt;
    run.phaseTime += dt;
    switch (run.phase) {
        case Component::CannonPhase::Idle:
            run.tilt = TiltToward(run.tilt, rest, step);
            if (bLoaded) { Enter(run, Component::CannonPhase::Tilting); }
            break;
        case Component::CannonPhase::Tilting:
            run.tilt = TiltToward(run.tilt, fire, step);
            if (!bLoaded) { Enter(run, Component::CannonPhase::Returning); }
            else if (run.tilt == fire) { Enter(run, Component::CannonPhase::Aimed); }
            break;
        case Component::CannonPhase::Aimed:
            if (!bLoaded) { Enter(run, Component::CannonPhase::Returning); }
            else if (run.phaseTime >= cannon.fireDelay) {
                Shoot(registry, ball, cannon.muzzle.Get(state, registry), cannon.launchSpeed);
                Enter(run, Component::CannonPhase::Fired);
            }
            break;
        case Component::CannonPhase::Fired:
            if (run.phaseTime >= cannon.returnDelay) { Enter(run, Component::CannonPhase::Returning); }
            break;
        case Component::CannonPhase::Returning:
            run.tilt = TiltToward(run.tilt, rest, step);
            if (run.tilt == rest) { Enter(run, Component::CannonPhase::Idle); }
            break;
    }
    if (bLoaded && (run.phase == Component::CannonPhase::Tilting || run.phase == Component::CannonPhase::Aimed)) {
        Hold(registry, ball, world->translation);
    }
    Pitch(registry, entity, run.tilt - previous);
}

#ifdef WDEBUG
static constexpr float PATH_GRAVITY = -9.81f;
static constexpr float PATH_STEP = 0.04f;
static constexpr float PATH_MAX_TIME = 8.0f;
static constexpr float PATH_MAX_DROP = 40.0f;
static constexpr float PATH_BALL_RADIUS = 0.5f;
static constexpr float SWEEP_RADIUS = 2.5f;
static constexpr int32_t SWEEP_SEGMENTS = 24;
static constexpr Vec4 PATH_COLOR{1.0f, 0.55f, 0.1f, 1.0f};
static constexpr Vec4 LIMIT_COLOR{0.9f, 0.15f, 0.15f, 1.0f};

static entt::entity ParentOf(Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto* node = registry.TryGet<Component::HierarchyComponent>(entity);
    return node ? node->parent : entt::null;
}

static entt::entity TurretOf(Engine::SystemRegistry& registry, entt::entity cannon)
{
    for (entt::entity e = cannon; registry.Valid(e); e = ParentOf(registry, e)) {
        if (registry.Has<Component::TurretComponent>(e)) { return e; }
    }
    return entt::null;
}

/** Whether a selected entity is `root`, inside it, or one of its turret's zones. */
static bool IsSelected(Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity root)
{
    for (const entt::entity selected : state->editor.selectedEntities) {
        const auto* zone = registry.TryGet<Component::TurretZoneComponent>(selected);
        if (zone && zone->turret.Get(state, registry) == root) { return true; }
        for (entt::entity e = selected; registry.Valid(e); e = ParentOf(registry, e)) {
            if (e == root) { return true; }
        }
    }
    return false;
}

/** `pose` carried along with the turret turned `degrees` further about its parent's +Y. */
static Transform Yawed(Engine::SystemRegistry& registry, entt::entity turret, const Transform& pose, float degrees)
{
    const auto* local = registry.TryGet<Component::TransformComponent>(turret);
    if (!local || degrees == 0.0f) { return pose; }
    const entt::entity parent = ParentOf(registry, turret);
    const Transform parentWorld = registry.Valid(parent) ? Component::ComputeWorldTransform(registry, parent) : Transform{};
    const Transform turned{local->translation, glm::angleAxis(glm::radians(degrees), Vec3(0.0f, 1.0f, 0.0f)) * local->rotation, local->scale};
    const Transform relative = Component::ComposeLocalFromWorld(Component::ComputeWorldTransform(registry, turret), pose);
    return Component::ComposeWorldTransform(Component::ComposeWorldTransform(parentWorld, turned), relative);
}

static void DrawPath(Render::ViewFamilyDebugDraws& draws, const Vec3& start, Vec3 velocity, const Vec4& color)
{
    Vec3 position = start;
    for (float t = 0.0f; t < PATH_MAX_TIME && position.y > start.y - PATH_MAX_DROP; t += PATH_STEP) {
        const Vec3 next = position + velocity * PATH_STEP + Vec3(0.0f, 0.5f * PATH_GRAVITY * PATH_STEP * PATH_STEP, 0.0f);
        velocity.y += PATH_GRAVITY * PATH_STEP;
        DEBUG_ADD_LINE(draws.debugLines, Core::DebugLine{.start = position, .end = next, .color = color, .width = 0.04f});
        position = next;
    }
}

static void DrawPath(Render::ViewFamilyDebugDraws& draws, const Transform& muzzle, float speed, const Vec4& color)
{
    DrawPath(draws, muzzle.translation, muzzle.rotation * Vec3(0.0f, speed, 0.0f), color);
}

static void DrawSweep(Render::ViewFamilyDebugDraws& draws, const Vec3& centre, const Vec3& facing, float fromDegrees, float toDegrees)
{
    const Vec3 flat(facing.x, 0.0f, facing.z);
    if (glm::dot(flat, flat) < 1e-6f) { return; }
    const Vec3 forward = glm::normalize(flat) * SWEEP_RADIUS;
    const auto at = [&](float degrees) { return centre + glm::angleAxis(glm::radians(degrees), Vec3(0.0f, 1.0f, 0.0f)) * forward; };
    DEBUG_ADD_LINE(draws.debugLines, Core::DebugLine{.start = centre, .end = at(fromDegrees), .color = LIMIT_COLOR, .width = 0.03f});
    DEBUG_ADD_LINE(draws.debugLines, Core::DebugLine{.start = centre, .end = at(toDegrees), .color = LIMIT_COLOR, .width = 0.03f});
    for (int32_t i = 0; i < SWEEP_SEGMENTS; ++i) {
        const float a = glm::mix(fromDegrees, toDegrees, static_cast<float>(i) / SWEEP_SEGMENTS);
        const float b = glm::mix(fromDegrees, toDegrees, static_cast<float>(i + 1) / SWEEP_SEGMENTS);
        DEBUG_ADD_LINE(draws.debugLines, Core::DebugLine{.start = at(a), .end = at(b), .color = LIMIT_COLOR, .width = 0.03f});
    }
}

void DrawSelectedLaunchers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (state->editor.selectedEntities.IsEmpty()) { return; }
    Render::ViewFamilyDebugDraws& draws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    for (const auto& [entity, piston] : registry.View<Component::PistonComponent>().each()) {
        const auto* headBody = glm::length(piston.launchDirection) > 1e-4f && IsSelected(state, registry, entity) ? Component::FindBody(registry, piston.head.Get(state, registry)) : nullptr;
        if (!headBody) { continue; }
        const Mat4 toWorld = physics.GetCenterOfMassTransform(headBody->bodyID);
        const AABB face = physics.GetLocalBounds(headBody->bodyID);
        const auto* run = registry.TryGet<Component::PistonRuntime>(entity);
        const float lift = PATH_BALL_RADIUS + piston.stroke - (run ? run->extended : 0.0f);
        const Vec3 start(toWorld * Vec4(0.5f * (face.min.x + face.max.x), face.max.y + lift, 0.5f * (face.min.z + face.max.z), 1.0f));
        DrawPath(draws, start, glm::normalize(Vec3(toWorld * Vec4(piston.launchDirection, 0.0f))) * piston.launchSpeed, PATH_COLOR);
    }
    for (const auto& [entity, cannon, local] : registry.View<Component::CannonComponent, Component::TransformComponent>().each()) {
        const entt::entity turret = TurretOf(registry, entity);
        if (!IsSelected(state, registry, turret != entt::null ? turret : entity)) { continue; }

        const Vec3 up = local.rotation * Vec3(0.0f, 1.0f, 0.0f);
        const auto* run = registry.TryGet<Component::CannonRuntime>(entity);
        const float fire = run && run->bAimed ? run->aimTilt : cannon.tiltDegrees;
        const Transform pivot = Component::ComputeWorldTransform(registry, entity);
        const Transform fired{pivot.translation, pivot.rotation * glm::angleAxis(glm::radians(glm::degrees(std::atan2(up.x, up.y)) - fire), Vec3(0.0f, 0.0f, 1.0f)), pivot.scale};
        const entt::entity muzzleEntity = cannon.muzzle.Get(state, registry);
        const Transform muzzle = registry.Valid(muzzleEntity) ? Component::ComposeWorldTransform(fired, Component::ComposeLocalFromWorld(pivot, Component::ComputeWorldTransform(registry, muzzleEntity))) : fired;
        DrawPath(draws, muzzle, cannon.launchSpeed, PATH_COLOR);

        const auto* limits = turret != entt::null ? registry.TryGet<Component::TurretComponent>(turret) : nullptr;
        if (!limits || !limits->bLimitYaw) { continue; }
        const auto* turned = registry.TryGet<Component::TurretRuntime>(turret);
        const float yaw = turned ? turned->yawDegrees : 0.0f;
        DrawPath(draws, Yawed(registry, turret, muzzle, limits->minYawDegrees - yaw), cannon.launchSpeed, LIMIT_COLOR);
        DrawPath(draws, Yawed(registry, turret, muzzle, limits->maxYawDegrees - yaw), cannon.launchSpeed, LIMIT_COLOR);
        DrawSweep(draws, Component::ComputeWorldTransform(registry, turret).translation, muzzle.rotation * Vec3(0.0f, 1.0f, 0.0f), limits->minYawDegrees - yaw, limits->maxYawDegrees - yaw);
    }
}
#endif

void UpdateLaunchers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    const float dt = state->timeFrame->deltaTime;
    const Ball ball = FindBall(ctx, registry);
    UpdateTurrets(state, registry, ball, dt);
    for (const auto& [entity, piston] : registry.View<Component::PistonComponent>().each()) {
        Component::PistonRuntime* existing = registry.TryGetMut<Component::PistonRuntime>(entity);
        Component::PistonRuntime added{.timer = piston.trigger == Component::PistonTrigger::Timer ? piston.startDelay : 0.0f};
        UpdatePiston(ctx, state, registry, piston, existing ? *existing : added, ball, IsPowered(registry, entity), dt);
        if (!existing) { registry.Set<Component::PistonRuntime>(entity, added); }
    }
    for (const auto& [entity, cannon] : registry.View<Component::CannonComponent>().each()) {
        Component::CannonRuntime* existing = registry.TryGetMut<Component::CannonRuntime>(entity);
        Component::CannonRuntime added{};
        UpdateCannon(state, registry, entity, cannon, existing ? *existing : added, ball, dt, !existing);
        if (!existing) { registry.Set<Component::CannonRuntime>(entity, added); }
    }
}
} // Ballance
