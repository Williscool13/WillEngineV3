//
// Created by William on 2026-03-21.
//

#ifndef WILL_ENGINE_GAMEPLAY_CAMERA_H
#define WILL_ENGINE_GAMEPLAY_CAMERA_H

#include <glm/glm.hpp>
#include "render/interface/render_interface.h"

namespace Physics
{
class PhysicsWorld;
}

namespace Ballance::Camera
{
struct OrbitCameraParams
{
    float distance{3.5f};
    float sideOffset{0.5f};
    float focusHeight{1.2f};

    float probeRadius{0.15f};
    /** The camera nearer than this to the ball's surface hides the ball. */
    float ballHideDistance{0.25f};
    float pushOutSpeed{4.0f};
    /** Gap kept between the pivot and whatever blocks it above the ball. */
    float pivotClearance{0.1f};
};

struct OrbitCameraState
{
    float currentDistance{0.0f};
    bool initialized{false};
    bool bBallHidden{false};
};

Render::ViewData ComputeOrbitCamera(
    glm::vec3 focusPosition,
    float yaw,
    float pitch,
    const OrbitCameraParams& params,
    float aspectRatio,
    float fovRadians,
    float nearPlane
);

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
    const Physics::PhysicsWorld* physicsWorld
);

Render::ViewData ComputeFixedFollowCamera(
    glm::vec3 targetPosition,
    glm::vec3 cameraOffset,
    float aspectRatio,
    float fovRadians,
    float nearPlane
);
} // Ballance::Camera

#endif //WILL_ENGINE_GAMEPLAY_CAMERA_H
