//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_BALLANCE_POWER_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_POWER_SYSTEMS_H

#include <entt/entt.hpp>

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Ballance
{
bool IsPowered(const Engine::SystemRegistry& registry, entt::entity entity);
void SetPowered(Engine::SystemRegistry& registry, entt::entity group, bool bPowered);
void UpdateIndicators(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
}

#endif //WILL_ENGINE_BALLANCE_POWER_SYSTEMS_H
