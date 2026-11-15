//
// Created by William on 2026-11-09.
//

#include "rope_component.h"

#include "engine/engine_api.h"
#include "engine/systems/command_queue.h"

namespace Engine::Component
{
void RopeRuntime::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto& run = registry.Get<RopeRuntime>(entity);
    for (const Physics::BodyHandle link : run.links) {
        registry.PushCommand({.type = CommandType::BodyDestroy, .payload = {.bodyId = link.value}});
    }
    for (uint32_t i = 0; i < 3; ++i) {
        const Core::RangeAllocator::Range model = i == 0 ? run.modelRange : Core::RangeAllocator::Range{};
        if (!run.templates[i].IsValid() && !run.instances[i].IsValid() && !model.IsValid()) { continue; }
        registry.PushCommand({.type = CommandType::MeshRelease,
                              .payload = {.meshRelease = {run.instances[i].offset, run.instances[i].count, model.offset, model.count, run.templates[i], Assets::StaticModelHandle::INVALID}}});
    }
    if (run.pendingTemplate.IsValid()) {
        registry.PushCommand({.type = CommandType::MeshRelease, .payload = {.meshRelease = {0, 0, 0, 0, run.pendingTemplate, Assets::StaticModelHandle::INVALID}}});
    }
    for (const uint32_t slot : run.deformSlots) {
        if (slot != ~0u) { registry.PushCommand({.type = CommandType::DeformSlotFree, .payload = {.deformSlot = slot}}); }
    }
}
}
