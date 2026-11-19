//
// Created by William on 2026-11-19.
//

#include "skinned_mesh_component.h"

#include "engine/engine_api.h"
#include "engine/systems/command_queue.h"

namespace Engine::Component
{
void SkinnedMeshRuntime::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto& run = registry.Get<SkinnedMeshRuntime>(entity);
    if (run.instances.IsValid() || run.modelRange.IsValid()) {
        registry.PushCommand({.type = CommandType::MeshRelease,
                              .payload = {.meshRelease = {run.instances.offset, run.instances.count, run.modelRange.offset, run.modelRange.count, Assets::StaticModelHandle::INVALID,
                                                          Assets::StaticModelHandle::INVALID}}});
    }
    for (const uint32_t slot : run.deformSlots) {
        registry.PushCommand({.type = CommandType::DeformSlotFree, .payload = {.deformSlot = slot}});
    }
    if (run.model.IsValid()) {
        registry.PushCommand({.type = CommandType::SkinnedModelRelease, .payload = {.skinnedModelHandle = run.model}});
    }
}
}
