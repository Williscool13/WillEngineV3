//
// Created by William on 2026-03-21.
//

#include "physics_player_controller.h"

#include "engine/include/engine_context.h"
#include "engine/input/input_frame.h"
#include "core/math/constants.h"
#include "engine/engine_api.h"
#include "engine/components/camera_components.h"
#include "engine/components/core_components.h"
#include "engine/components/render_components.h"
#include "engine/systems/camera_system.h"
#include "engine/systems/render_systems.h"
#include "game/ballance/fwd_components.h"
#include "game/input/game_actions.h"
#include "physics/physics_world.h"

namespace Ballance
{
static void SetBallVisible(Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity ball, bool bVisible)
{
    auto apply = [&](entt::entity entity) {
        auto* flags = registry.TryGetMut<Component::RenderFlagsRuntime>(entity);
        const auto* authored = registry.TryGet<Component::RenderFlagsComponent>(entity);
        if (!flags || !authored || flags->bVisible == (bVisible && authored->bVisible)) { return; }
        flags->bVisible = bVisible && authored->bVisible;
        Engine::EvaluateInstanceRenderState(state, entity, registry);
    };
    apply(ball);
    for (auto [entity, hierarchy] : registry.View<Component::HierarchyComponent>().each()) {
        for (entt::entity parent = hierarchy.parent; parent != entt::null;) {
            if (parent == ball) {
                apply(entity);
                break;
            }
            const auto* up = registry.TryGet<Component::HierarchyComponent>(parent);
            parent = up ? up->parent : entt::null;
        }
    }
}

void PhysicsPlayerController::Initialize(Engine::EngineState* gameState, Engine::EngineContext* ctx, glm::vec3 spawnPosition, Engine::SystemRegistry& registry)
{
    character.emplace();
    character->Initialize(gameState, ctx, spawnPosition, registry);

    cameraParams = {};
    cameraParams.sideOffset = 0;
    cameraState = {};
}

void PhysicsPlayerController::Update(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    const float deltaTime = state->timeFrame->deltaTime;

    glm::vec3 moveInput{0.0f};
    bool jumpRequested = false;

    const Engine::CameraOverride& camOverride = state->playtest.cameraOverride;
    const bool bOverride = camOverride.mode != Engine::CameraOverride::Mode::None;

    if (state->inputContext == Engine::InputContext::Gameplay) {
        if (!bOverride) {
            const Engine::ActionState& lookAction = state->input.GetActionState(Game::Actions::ACTION_LOOK);
            lookYaw += glm::radians(-lookAction.axis.x * lookSpeed) * deltaTime;
            lookPitch += glm::radians(-lookAction.axis.y * lookSpeed) * deltaTime;

            const Engine::ActionState& gamepadLookAction = state->input.GetActionState(Game::Actions::ACTION_LOOK_GAMEPAD);
            lookYaw += glm::radians(-gamepadLookAction.axis.x * gamepadLookSpeed) * deltaTime;
            lookPitch += glm::radians(gamepadLookAction.axis.y * gamepadLookSpeed) * deltaTime;

            lookPitch = glm::clamp(lookPitch, glm::radians(-89.0f), glm::radians(89.0f));
        }

        const glm::quat horizontalRotation = glm::angleAxis(lookYaw, WORLD_UP);
        glm::vec3 forward = horizontalRotation * WORLD_FORWARD;
        if (bOverride) {
            glm::vec3 overrideForward = camOverride.mode == Engine::CameraOverride::Mode::Held ? camOverride.rotation * WORLD_FORWARD : character->GetInterpolatedPosition(registry) - camOverride.translation;
            overrideForward.y = 0.0f;
            if (glm::length(overrideForward) > DIRECTION_EPSILON) {
                forward = glm::normalize(overrideForward);
            }
        }
        const glm::vec3 right = glm::cross(forward, WORLD_UP);

        const Engine::ActionState& moveAction = state->input.GetActionState(Game::Actions::ACTION_MOVE);
        moveInput += forward * moveAction.axis.y;
        moveInput += right * moveAction.axis.x;

        if (glm::length(moveInput) > 0.001f) {
            moveInput = glm::normalize(moveInput);
        }

        jumpRequested = state->input.GetActionState(Game::Actions::ACTION_JUMP).pressed;
    }

    character->Update(deltaTime, moveInput, jumpRequested, &registry.Service<Physics::PhysicsWorld>(), registry);

    // Camera always updates (even when cursor released, so the view doesn't freeze)
    glm::vec3 characterPos = character->GetInterpolatedPosition(registry);
    const float aspectRatio = state->projectConfig.ResolvedGameAspect(static_cast<float>(ctx->windowContext.viewportWidth) / static_cast<float>(ctx->windowContext.viewportHeight));
    const float fov = glm::radians(state->projectConfig.gameCameraFovDegrees);
    const float nearPlane = state->projectConfig.gameCameraNearPlane;
    Render::ViewData viewData{};
    if (camOverride.mode == Engine::CameraOverride::Mode::Held) {
        viewData = Engine::BuildPerspectiveView(camOverride.translation, camOverride.rotation * WORLD_FORWARD, WORLD_UP, aspectRatio, fov, nearPlane);
    }
    else if (camOverride.mode == Engine::CameraOverride::Mode::Track) {
        const glm::vec3 toPlayer = characterPos - camOverride.translation;
        const glm::vec3 forward = glm::length(toPlayer) > POSITION_EPSILON ? glm::normalize(toPlayer) : camOverride.rotation * WORLD_FORWARD;
        viewData = Engine::BuildPerspectiveView(camOverride.translation, forward, WORLD_UP, aspectRatio, fov, nearPlane);
    }
    else {
        viewData = Camera::ComputeOrbitCameraSwept(
            characterPos, lookYaw, lookPitch,
            cameraParams, aspectRatio,
            fov, nearPlane,
            deltaTime, cameraState, &registry.Service<Physics::PhysicsWorld>()
        );
    }

    const bool bHideBall = !bOverride && glm::distance(viewData.cameraPos, characterPos) < character->GetRadius() + cameraParams.ballHideDistance;
    if (bHideBall != cameraState.bBallHidden) {
        cameraState.bBallHidden = bHideBall;
        SetBallVisible(state, registry, character->GetEntity(), !bHideBall);
    }

    auto cameraView = registry.View<Component::GameCameraTag, Engine::Mut<Component::CameraRuntime>, Engine::Mut<Component::TransformComponent>>();
    for (auto camEntity : cameraView) {
        auto& camera = cameraView.get<Component::CameraRuntime>(camEntity);
        auto& transform = cameraView.get<Component::TransformComponent>(camEntity);
        camera.currentViewData = viewData;
        // Mirror the pose into the transform (editor eject reads it)
        transform.translation = viewData.cameraPos;
        const glm::vec3 f = glm::normalize(viewData.cameraForward);
        glm::vec3 right = glm::cross(f, WORLD_UP);
        const float rightLen = glm::length(right);
        if (rightLen > DIRECTION_EPSILON) {
            right /= rightLen;
            const glm::vec3 up = glm::cross(right, f);
            transform.rotation = glm::normalize(glm::quat_cast(glm::mat3(right, up, -f)));
        }
    }
}

void PhysicsPlayerController::Shutdown(const Physics::PhysicsWorld* physicsWorld, Engine::SystemRegistry& registry)
{
    character->Shutdown(physicsWorld, registry);
    character.reset();
}
} // Ballance
