//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_CONSTRAINT_SYSTEM_H
#define WILL_ENGINE_CONSTRAINT_SYSTEM_H

#include <entt/entt.hpp>

#include "core/containers/span.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;

void UpdateConstraints(EngineContext* ctx, EngineState* state, SystemRegistry& registry);

/** Before `broken` is destroyed. */
void MoveConstraintsToPieces(SystemRegistry& registry, entt::entity broken, Core::Span<const entt::entity> pieces);
} // Engine

#endif //WILL_ENGINE_CONSTRAINT_SYSTEM_H
