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

#ifdef WDEBUG
/** For each cannon whose turret (or itself, unmounted) is selected or holds a selected entity: its shot at the firing tilt, and with yaw limits the shots at both limits and the swept arc. */
void DrawSelectedLaunchers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
#endif
} // Ballance

#endif //WILL_ENGINE_BALLANCE_LAUNCHER_SYSTEMS_H
