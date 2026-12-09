//
// Created by William on 2026-12-08.
//

#ifndef WILL_ENGINE_BALLANCE_GRAPPLE_SYSTEMS_H
#define WILL_ENGINE_BALLANCE_GRAPPLE_SYSTEMS_H

#include "engine/core/registry.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
}

namespace Ballance
{
void UpdateGrapple(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
#ifdef WDEBUG
void DrawGrappleRanges(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
#endif
} // Ballance

#endif //WILL_ENGINE_BALLANCE_GRAPPLE_SYSTEMS_H
