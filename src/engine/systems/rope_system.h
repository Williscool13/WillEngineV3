//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_ROPE_SYSTEM_H
#define WILL_ENGINE_ROPE_SYSTEM_H

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;

void UpdateRopes(EngineContext* ctx, EngineState* state, SystemRegistry& registry);
} // Engine

#endif //WILL_ENGINE_ROPE_SYSTEM_H
