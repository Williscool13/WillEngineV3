//
// Created by William on 2026-03-26.
//

#ifndef WILL_ENGINE_BALLANCE_CHECKPOINT_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_CHECKPOINT_SYSTEMS_H

#include "engine/core/registry.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
}

namespace Ballance
{
void ConnectCheckpointObservers(Engine::Registry& registry);
void DisconnectCheckpointObservers(Engine::Registry& registry);

void CheckpointUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

#if WILL_EDITOR
/** Pickable sprites where the ball appears: the player-spawn icon on each PlayerSpawn, the generic icon on each checkpoint's respawn point. Clicking selects the entity. */
void GatherSpawnSprites(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
#endif
void DeathZoneUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
} // Ballance

#endif //WILL_ENGINE_BALLANCE_CHECKPOINT_SYSTEMS_H
