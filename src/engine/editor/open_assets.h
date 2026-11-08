//
// Created by William on 2026-11-08.
//

#ifndef WILL_ENGINE_OPEN_ASSETS_H
#define WILL_ENGINE_OPEN_ASSETS_H

#include <cstdint>

namespace Engine
{
enum class OpenAssetKind : uint8_t;
struct EngineContext;
struct EngineState;
class SystemRegistry;

void SyncOpenAssets(EngineContext* ctx, EngineState* state, SystemRegistry& registry);

void BeginOpenAssetWrite(EngineState* state, OpenAssetKind kind, uint64_t id);
void EndOpenAssetWrite(EngineState* state, OpenAssetKind kind, uint64_t id);

void ReleaseOpenAssetLock(EngineState* state, OpenAssetKind kind, uint64_t id);
}

#endif //WILL_ENGINE_OPEN_ASSETS_H
