//
// Created by William on 2026-12-11.
//

#ifndef WILL_ENGINE_BALLANCE_PROGRESS_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_PROGRESS_SYSTEMS_H

#include <cstdint>

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Ballance
{
/** The first ProgressComponent's flags; zero when the scene has none or nothing is set yet. */
uint64_t GetProgressFlags(const Engine::SystemRegistry& registry);

/** False for a negative or out of range flag. */
bool IsProgressFlagSet(uint64_t flags, int32_t flag);

void SetProgressFlag(Engine::SystemRegistry& registry, uint32_t flag);

/** Gives the ProgressComponent its runtime on the first running frame, holding its bStartSet flags in editor builds. */
void InitProgress(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void RegisterProgressCommands(Engine::EngineState* state);
}

#endif //WILL_ENGINE_BALLANCE_PROGRESS_SYSTEMS_H
