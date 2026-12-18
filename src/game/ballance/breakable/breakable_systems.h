//
// Created by William on 2026-10-17.
//

#ifndef WILL_ENGINE_BALLANCE_BREAKABLE_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_BREAKABLE_SYSTEMS_H

#include "core/types/math.h"
#include "engine/core/registry.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
}

namespace Ballance
{
void RegisterBreakableCommands(Engine::EngineState* state);

void ConnectBreakableObservers(Engine::Registry& registry);
void DisconnectBreakableObservers(Engine::Registry& registry);

/** Gives each BreakableComponent a BreakableRuntime holding its broken model and per-node hulls once they can be loaded. */
void AcquireBreakableAssets(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void UpdateSelfDestruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

/**
 * Spawns pieces for started DebrisBurstComponents and deletes pieces past their lifetime.
 * @param ctx
 * @param state
 * @param registry
 */
void UpdateDebrisBursts(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
/**
 * Clears last frame's ImpactRequests before setting this frame's.
 * @param ctx
 * @param state
 * @param registry
 */
void UpdateImpactTriggers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

/**
 * A light riding a dynamic body goes out for good when that body hits something at 2 m/s or more.
 * @param ctx
 * @param state
 * @param registry
 */
void LightsOutOnLanding(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void BreakOnImpact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void DentOnImpact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void ShatterOnImpact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void ShatterOnContact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

/** Breaks every breakable the ball started touching with a closing speed of `impactBreakSpeed` or more along the contact normal. */
void BallImpactBreaks(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

/**
 * Spawns the entity's broken model as one dynamic shard per mesh node, each moving with the entity's velocity at its centre of mass plus up to `impactCarry` of `impactVelocity`
 * (falling off from `impactPoint` with `impactRadius`), and destroys the entity at the end of the frame. Nodes named Stump* stay where they are as static bodies.
 * The shards spawn through RunExclusive; breaking an entity twice before they do spawns them once.
 * A procedural box with `splitCount` over 1 and no broken model instead splits along its height into boxes with matching fractured ends.
 * @return false when the entity has no BreakableComponent or its broken model is not loaded yet
 */
bool Break(Engine::EngineContext* ctx, entt::entity entity, Engine::SystemRegistry& registry, Vec3 impactVelocity = Vec3(0.0f), const Vec3* impactPoint = nullptr);
} // Ballance

#endif //WILL_ENGINE_BALLANCE_BREAKABLE_SYSTEMS_H
