//
// Created by William on 2026-11-19.
//

#ifndef WILL_ENGINE_SKINNED_MESH_SYSTEM_H
#define WILL_ENGINE_SKINNED_MESH_SYSTEM_H
#include <cstdint>

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;

void UpdateSkinnedMeshes(EngineContext* ctx, EngineState* state, SystemRegistry& registry);
} // Engine

#endif //WILL_ENGINE_SKINNED_MESH_SYSTEM_H
