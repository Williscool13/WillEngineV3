//
// Created by William on 2026-12-06.
//

#ifndef WILL_ENGINE_BALLANCE_POWERUP_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_POWERUP_SYSTEMS_H

#include "engine/core/registry.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
}

namespace Ballance
{
void CollectPowerups(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
} // Ballance

#endif //WILL_ENGINE_BALLANCE_POWERUP_SYSTEMS_H
