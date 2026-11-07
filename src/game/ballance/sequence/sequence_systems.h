//
// Created by William on 2026-11-07.
//

#ifndef WILL_ENGINE_BALLANCE_SEQUENCE_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_SEQUENCE_SYSTEMS_H

#include <entt/entt.hpp>

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Ballance
{
void UpdateSequences(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

float MachineTimeScale(const Engine::SystemRegistry& registry, entt::entity entity);

void RegisterSequenceCommands(Engine::EngineState* state);
}

#endif //WILL_ENGINE_BALLANCE_SEQUENCE_SYSTEMS_H
