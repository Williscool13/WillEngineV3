//
// Created by William on 2026-11-05.
//

#ifndef WILL_ENGINE_BALLANCE_LAUNCHER_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_LAUNCHER_SYSTEMS_H

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Ballance
{
/** Turns each turret while the ball is in one of its zones, steps every piston, launching what is on its face, and every cannon, shooting the ball it holds. */
void UpdateLaunchers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
} // Ballance

#endif //WILL_ENGINE_BALLANCE_LAUNCHER_SYSTEMS_H
