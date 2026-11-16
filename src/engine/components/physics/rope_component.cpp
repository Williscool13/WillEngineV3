//
// Created by William on 2026-11-09.
//

#include "rope_component.h"

#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "engine/engine_api.h"
#include "engine/reflection/reflection_serialize.h"
#include "engine/systems/command_queue.h"

namespace Engine::Component
{
void RopeRuntime::SerializeRuntime(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity, Core::TextWriter& w)
{
    const auto& run = registry.Get<RopeRuntime>(entity);
    if (!run.bMoved || run.links.IsEmpty()) { return; }
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    if (run.cutJoints != 0) { w.Key("cutJoints", run.cutJoints); }
    w.Count("links", static_cast<uint32_t>(run.links.Size()));
    for (const Physics::BodyHandle link : run.links) {
        const Mat4 transform = physics.GetCenterOfMassTransform(link);
        w.BeginBlock(ELEMENT_BLOCK);
        w.Key("position", Vec3(transform[3]));
        w.Key("rotation", glm::normalize(glm::quat_cast(Mat3(transform))));
        w.Key("linearVelocity", physics.GetLinearVelocity(link));
        w.Key("angularVelocity", physics.GetAngularVelocity(link));
        w.Key("awake", physics.IsAwake(link));
        w.EndBlock();
    }
}

void RopeRuntime::DeserializeRuntime(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Core::TextReader& r)
{
    if (!r.Has("links")) { return; }
    RopePoseRequest request{.cutJoints = r.U64("cutJoints")};
    r.ForEachRecord("links", [&request](const Core::TextReader& link) {
        if (request.links.IsFull()) { return; }
        request.links.PushBack(Physics::BodyPose{
            .position = link.Vec3("position"),
            .rotation = link.Quat("rotation"),
            .linearVelocity = link.Vec3("linearVelocity"),
            .angularVelocity = link.Vec3("angularVelocity"),
            .bAwake = link.Bool("awake", true),
        });
    });
    registry.Set<RopePoseRequest>(entity, request);
}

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
