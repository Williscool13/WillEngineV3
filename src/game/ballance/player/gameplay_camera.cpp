//
// Created by William on 2026-03-21.
//

#include "gameplay_camera.h"

#include <glm/gtc/quaternion.hpp>

#include "core/math/constants.h"
#include "engine/systems/camera_system.h"
#include "physics/physics_world.h"
#include "game/ballance/ballance_layers.h"

namespace Ballance::Camera
{
static Render::ViewData BuildViewData(glm::vec3 cameraPos, glm::vec3 focusPoint, float aspectRatio, float fovRadians, float nearPlane)
{
    Render::ViewData vd = Engine::BuildPerspectiveView(cameraPos, focusPoint - cameraPos, WORLD_UP, aspectRatio, fovRadians, nearPlane);
    vd.cameraLookAt = focusPoint;
    return vd;
}

static void ComputeOrbitVectors(glm::vec3 focusPosition, float yaw, float pitch, const OrbitCameraParams& params,
                                glm::vec3& outFocusPoint, glm::vec3& outDirection, glm::vec3& outRight)
{
    constexpr float pitchLimit = glm::radians(89.0f);
    float clampedPitch = glm::clamp(pitch, -pitchLimit, pitchLimit);
    const glm::quat orbitRotation = glm::angleAxis(yaw, WORLD_UP) * glm::angleAxis(clampedPitch, WORLD_RIGHT);
    outDirection = orbitRotation * WORLD_FORWARD;
    outRight = orbitRotation * WORLD_RIGHT;
    outFocusPoint = focusPosition + glm::vec3(0.0f, params.focusHeight, 0.0f);
}

Render::ViewData ComputeOrbitCamera(
    glm::vec3 focusPosition,
    float yaw,
    float pitch,
    const OrbitCameraParams& params,
    float aspectRatio,
    float fovRadians,
    float nearPlane)
{
    glm::vec3 focusPoint, direction, right;
    ComputeOrbitVectors(focusPosition, yaw, pitch, params, focusPoint, direction, right);

    glm::vec3 cameraPos = focusPoint - direction * params.distance + right * params.sideOffset;
    return BuildViewData(cameraPos, focusPoint, aspectRatio, fovRadians, nearPlane);
}

Render::ViewData ComputeOrbitCameraSwept(
    glm::vec3 focusPosition,
    float yaw,
    float pitch,
    const OrbitCameraParams& params,
    float aspectRatio,
    float fovRadians,
    float nearPlane,
    float deltaTime,
    OrbitCameraState& state,
    const Physics::PhysicsWorld* physicsWorld)
{
    if (!state.initialized) {
        state.currentDistance = params.distance;
        state.initialized = true;
    }

    glm::vec3 focusPoint, direction, right;
    ComputeOrbitVectors(focusPosition, yaw, pitch, params, focusPoint, direction, right);

    const glm::vec3 arm = -direction * params.distance + right * params.sideOffset;
    const float armLength = glm::length(arm);
    float allowedDistance = armLength;

    if (physicsWorld) {
        constexpr uint32_t IGNORED_LAYERS = Layers::Bit(Layers::PLAYER) | Layers::Bit(Layers::SENSOR) | Layers::Bit(Layers::DEBRIS) | Layers::Bit(Layers::CAMERA_PASSTHROUGH);
        const float nearHalfHeight = nearPlane * glm::tan(fovRadians * 0.5f);
        const float probeRadius = glm::max(params.probeRadius, glm::length(glm::vec3(nearHalfHeight * aspectRatio, nearHalfHeight, nearPlane)));
        Physics::CastHit hit;
        const glm::vec3 rise = focusPoint - focusPosition;
        const float riseLength = glm::length(rise);
        if (riseLength > 0.001f) {
            const glm::vec3 riseDir = rise / riseLength;
            const float reach = riseLength + params.pivotClearance;
            if (physicsWorld->CastSphere(probeRadius, focusPosition, riseDir * reach, hit, {}, IGNORED_LAYERS)) {
                focusPoint = focusPosition + riseDir * glm::clamp(hit.fraction * reach - params.pivotClearance, 0.0f, riseLength);
            }
        }

        if (armLength > 0.001f && physicsWorld->CastSphere(probeRadius, focusPoint, arm, hit, {}, IGNORED_LAYERS)) {
            allowedDistance = hit.fraction * armLength;
        }
    }

    if (allowedDistance < state.currentDistance) {
        state.currentDistance = allowedDistance;
    }
    else {
        state.currentDistance = glm::mix(state.currentDistance, allowedDistance, glm::min(1.0f, params.pushOutSpeed * deltaTime));
    }

    const glm::vec3 cameraPos = armLength > 0.001f ? focusPoint + arm * (state.currentDistance / armLength) : focusPoint;
    return BuildViewData(cameraPos, focusPoint, aspectRatio, fovRadians, nearPlane);
}

Render::ViewData ComputeFixedFollowCamera(
    glm::vec3 targetPosition,
    glm::vec3 cameraOffset,
    float aspectRatio,
    float fovRadians,
    float nearPlane)
{
    glm::vec3 cameraPos = targetPosition + cameraOffset;
    return BuildViewData(cameraPos, targetPosition, aspectRatio, fovRadians, nearPlane);
}
} // Ballance::Camera
