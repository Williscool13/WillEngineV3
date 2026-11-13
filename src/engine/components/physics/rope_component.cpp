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
    for (const entt::entity segment : run.segments) {
        registry.PushCommand({.type = CommandType::DestroyEntity, .entity = segment});
    }
    for (const Physics::BodyHandle link : run.links) {
        registry.PushCommand({.type = CommandType::BodyDestroy, .payload = {.bodyId = link.value}});
    }
    for (const Assets::StaticModelHandle handle : run.templates) {
        if (handle.IsValid()) { registry.PushCommand({.type = CommandType::MeshRelease, .payload = {.meshRelease = {0, 0, 0, 0, handle, Assets::StaticModelHandle::INVALID}}}); }
    }
    for (const uint32_t slot : run.deformSlots) {
        if (slot != ~0u) { registry.PushCommand({.type = CommandType::DeformSlotFree, .payload = {.deformSlot = slot}}); }
    }
}
}
