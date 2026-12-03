//
// Created by William on 2025-12-21.
//

#ifndef WILL_ENGINE_CAMERA_SYSTEM_H
#define WILL_ENGINE_CAMERA_SYSTEM_H
#include "render/interface/render_interface.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Engine
{
void UpdateEditorCamera(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

/** True when the editor camera is the one rendered: editing in the editor, or the debug camera is on. */
bool UsesEditorCamera(const Engine::EngineState* state);

/** Renders the editor camera in place of the game camera, starting from the game camera's pose when it was not already rendered. */
void EnableDebugCamera(Engine::EngineState* state, Engine::SystemRegistry& registry);

void BuildViewFamily(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

Render::ViewData BuildPerspectiveView(glm::vec3 pos, glm::vec3 forward, glm::vec3 up, float aspectRatio, float fovRadians, float nearPlane);
} // Engine

#endif //WILL_ENGINE_CAMERA_SYSTEM_H
