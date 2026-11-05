//
// Created by William on 2026-11-05.
//

#ifndef WILL_ENGINE_PHYSICS_LAYER_SETTINGS_H
#define WILL_ENGINE_PHYSICS_LAYER_SETTINGS_H

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Engine
{
/** The object layers and their collision matrix; edits apply live, Save writes config/physics.wconfig. */
void DrawPhysicsLayersWindow(Engine::EngineState* state, Engine::SystemRegistry& registry);
} // Engine

#endif //WILL_ENGINE_PHYSICS_LAYER_SETTINGS_H
