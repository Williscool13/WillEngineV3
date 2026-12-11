//
// Created by William on 2026-12-08.
//

#include "grapple_systems.h"

#include <cmath>

#include <tracy/Tracy.hpp>

#include "engine/engine_api.h"
#include "engine/components/camera_components.h"
#include "engine/components/core_components.h"
#include "engine/components/render_components.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/rope_component.h"
#include "engine/include/engine_context.h"
#include "engine/input/input_frame.h"
#include "engine/systems/render_systems.h"
#include "game/ballance/state.h"
#include "game/ballance/grapple/grapple_component.h"
#include "game/input/game_actions.h"
#include "physics/physics_world.h"

namespace Ballance
{
static constexpr float SNAP_STRETCH = 1.5f;

static void ShowEntity(Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, bool bShow)
{
    auto* flags = entity != entt::null ? registry.TryGetMut<Component::RenderFlagsRuntime>(entity) : nullptr;
    const auto* authored = entity != entt::null ? registry.TryGet<Component::RenderFlagsComponent>(entity) : nullptr;
    if (!flags || !authored || flags->bVisible == (bShow && authored->bVisible)) { return; }
    flags->bVisible = bShow && authored->bVisible;
    Engine::EvaluateInstanceRenderState(state, entity, registry);
}

static Physics::BodyHandle CarrierBody(const Engine::SystemRegistry& registry, entt::entity entity)
{
    while (entity != entt::null) {
        if (const auto* body = Component::FindBody(registry, entity)) { return body->bodyID; }
        const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(entity);
        entity = hierarchy ? hierarchy->parent : entt::null;
    }
    return {};
}

static Quat FittingRotation(const Vec3& along, const Vec3& holeAxis)
{
    Vec3 z = holeAxis - along * glm::dot(holeAxis, along);
    if (glm::dot(z, z) < 1e-6f) { z = glm::cross(along, std::abs(along.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f)); }
    z = glm::normalize(z);
    return glm::quat_cast(Mat3(glm::cross(along, z), along, z));
}

static bool ScreenOffset(const Render::ViewData& view, const Vec3& point, float& offset)
{
    const Vec3 local = view.view * Vec4(point, 1.0f);
    if (local.z >= -1e-3f) { return false; }
    const float halfHeight = std::tan(view.fovRadians * 0.5f) * -local.z;
    const Vec2 screen(local.x / (halfHeight * view.aspectRatio), local.y / halfHeight);
    offset = glm::length(screen);
    return std::abs(screen.x) <= 1.0f && std::abs(screen.y) <= 1.0f;
}

static void Release(Physics::PhysicsWorld& physics, GrappleState& grapple)
{
    if (grapple.constraint.IsValid() && physics.IsConstraintAlive(grapple.constraint)) {
        physics.DestroyConstraint(grapple.constraint);
    }
    grapple.constraint = Physics::ConstraintHandle::INVALID;
    grapple.point = entt::null;
}

void UpdateGrapple(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    if (!character) { return; }
    GrappleState& grapple = character->GetGrapple();
    Physics::PhysicsWorld& physics = registry.ServiceMut<Physics::PhysicsWorld>();
    const auto* ballBody = Component::FindBody(registry, character->GetEntity());
    const Vec3 ball = character->GetInterpolatedPosition(registry);

    if (grapple.point != entt::null) {
        const bool bGone = !registry.Valid(grapple.point) || !ballBody || !physics.IsConstraintAlive(grapple.constraint);
        const bool bYanked = !bGone && glm::length(ball - Component::ComputeWorldTransform(registry, grapple.point).translation) > grapple.length * SNAP_STRETCH + 1.0f;
        if (bGone || bYanked) {
            Release(physics, grapple);
            registry.Remove<Component::GrappleLaunchRuntime>(character->GetEntity());
        }
    }

    const Render::ViewData* view = nullptr;
    for (const auto& [entity, camera] : registry.View<Component::GameCameraTag, Component::CameraRuntime>().each()) { view = &camera.currentViewData; }

    entt::entity target = entt::null;
    if (grapple.bUnlocked && grapple.point == entt::null) {
        bool bTargetInView = false;
        float best = 0.0f;
        for (const auto& [entity, point] : registry.View<Component::GrapplePointComponent>().each()) {
            const Vec3 position = Component::ComputeWorldTransform(registry, entity).translation;
            const float distance = glm::length(position - ball);
            if (distance > point.range) { continue; }
            float offset = 0.0f;
            const bool bInView = view && ScreenOffset(*view, position, offset);
            const float score = bInView ? offset : distance;
            if (target == entt::null || (bInView && !bTargetInView) || (bInView == bTargetInView && score < best)) {
                target = entity;
                bTargetInView = bInView;
                best = score;
            }
        }
    }

    const bool bPressed = grapple.bPressQueued || (state->inputContext == Engine::InputContext::Gameplay && state->input.GetActionState(Game::Actions::ACTION_GRAPPLE).pressed);
    grapple.bPressQueued = false;
    if (grapple.point != entt::null) {
        registry.Set<Component::GrappleLaunchRuntime>(character->GetEntity(), Component::GrappleLaunchRuntime{.timeLeft = registry.Get<Component::GrapplePointComponent>(grapple.point).launchWindow});
    }
    else if (const auto* launch = registry.TryGet<Component::GrappleLaunchRuntime>(character->GetEntity())) {
        const float timeLeft = launch->timeLeft - state->timeFrame->deltaTime;
        if (timeLeft > 0.0f) { registry.Set<Component::GrappleLaunchRuntime>(character->GetEntity(), Component::GrappleLaunchRuntime{.timeLeft = timeLeft}); }
        else { registry.Remove<Component::GrappleLaunchRuntime>(character->GetEntity()); }
    }
    if (bPressed && grapple.point != entt::null) {
        Release(physics, grapple);
    }
    else if (bPressed && target != entt::null && ballBody) {
        const Vec3 anchor = Component::ComputeWorldTransform(registry, target).translation;
        const Vec3 body = physics.GetPosition(ballBody->bodyID);
        grapple.length = glm::max(glm::length(anchor - body), registry.Get<Component::GrapplePointComponent>(target).length);
        grapple.constraint = physics.CreateConstraint(Physics::ConstraintDesc{
            .type = Physics::ConstraintType::Distance, .bodyA = ballBody->bodyID, .bodyB = CarrierBody(registry, target), .point = body, .distancePointB = anchor, .distanceMin = 0.0f, .distanceMax = grapple.length, .bDebugDraw = false});
        if (grapple.constraint.IsValid()) {
            grapple.point = target;
            target = entt::null;
        }
    }

    entt::entity fitting = entt::null;
    Component::GrappleHookEndComponent fittingDesc{};
    for (const auto& [entity, hookEnd] : registry.View<Component::GrappleHookEndComponent>().each()) {
        fitting = entity;
        fittingDesc = hookEnd;
    }
    ShowEntity(state, registry, fitting, grapple.point != entt::null);

    for (const auto& [entity, point] : registry.View<Component::GrapplePointComponent>().each()) {
        ShowEntity(state, registry, point.marker.Get(state, registry), entity == target);
        const entt::entity line = point.line.Get(state, registry);
        const bool bHooked = entity == grapple.point;
        if (bHooked && line != entt::null) {
            const Transform eye = Component::ComputeWorldTransform(registry, entity);
            Vec3 ropeStart = eye.translation;
            float ropeLength = grapple.length;
            const Vec3 toBall = ball - eye.translation;
            const float distance = glm::length(toBall);
            if (fitting != entt::null && distance > 1e-3f) {
                const Vec3 along = toBall / distance;
                const Vec3 holeAxis = eye.rotation * Vec3(0.0f, 0.0f, 1.0f);
                const Vec3 inPlane = along - holeAxis * glm::dot(along, holeAxis);
                const Vec3 rim = glm::dot(inPlane, inPlane) > 1e-6f ? glm::normalize(inPlane) : eye.rotation * Vec3(0.0f, -1.0f, 0.0f);
                Component::TransformComponent transform = registry.Get<Component::TransformComponent>(fitting);
                transform.translation = eye.translation + rim * fittingDesc.bearing;
                transform.rotation = FittingRotation(along, holeAxis);
                registry.Set<Component::TransformComponent>(fitting, transform);
                registry.Set<Component::DirtyTransformRequest>(fitting);
                ropeStart = transform.translation + along * fittingDesc.ropeExit;
                ropeLength = glm::max(grapple.length - fittingDesc.bearing - fittingDesc.ropeExit, 0.1f);
            }
            registry.Set<Component::RopeSpanRuntime>(line, Component::RopeSpanRuntime{.a = ropeStart, .b = ball, .length = ropeLength});
        }
        else if (line != entt::null) {
            registry.Remove<Component::RopeSpanRuntime>(line);
        }
        if (bHooked && grapple.length > point.length) {
            grapple.length = glm::max(point.length, grapple.length - point.reelSpeed * state->timeFrame->deltaTime);
            physics.SetDistanceLimits(grapple.constraint, 0.0f, grapple.length);
        }
        if (bHooked && ballBody && point.damping > 0.0f) {
            const float mass = registry.Get<Component::PhysicsBodyDesc>(character->GetEntity()).mass;
            const float slowed = 1.0f - std::exp(-point.damping * state->timeFrame->deltaTime);
            physics.AddImpulse(ballBody->bodyID, -physics.GetLinearVelocity(ballBody->bodyID) * (slowed * mass));
        }
    }
    grapple.target = target;
}

#ifdef WDEBUG
static constexpr Vec4 RANGE_COLOR{0.2f, 0.7f, 1.0f, 0.03f};

void DrawGrappleRanges(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (!ctx->GetGameState<State>()->debugMenu.bGrappleRanges) { return; }
    Render::ViewFamilyDebugDraws& draws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    for (const auto& [entity, point] : registry.View<Component::GrapplePointComponent>().each()) {
        DEBUG_ADD_SOLID_SPHERE(draws.debugSolidSpheres, Render::DebugSolidSphere{.center = Component::ComputeWorldTransform(registry, entity).translation, .radius = point.range, .color = RANGE_COLOR});
    }
}
#endif
} // Ballance
