//
// Created by William on 2026-11-09.
//

#include "constraint_component.h"

#include <imgui.h>

#include "render/interface/render_interface.h"
#include "engine/components/component_editor.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/rope_component.h"
#include "engine/editor/reflected_inspector.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/systems/command_queue.h"

namespace Engine::Component
{
void ConstraintRuntime::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto& runtime = registry.Get<ConstraintRuntime>(entity);
    if (runtime.handle.IsValid()) {
        registry.PushCommand({.type = CommandType::ConstraintDestroy, .payload = {.constraint = runtime.handle}});
    }
}

bool IsEndGone(const Engine::SystemRegistry& registry, const EntityRef& end, entt::entity entity)
{
    return end.stableId.IsValid() && !registry.Valid(entity);
}

Engine::ComponentEditorResult ConstraintComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    const ComponentEditorResult result = DrawReflectedComponentEditor<ConstraintComponent>(ctx, state, registry, edit, name);

    constexpr glm::vec4 AXIS_COLOR{0.3f, 0.7f, 1.0f, 1.0f};
    constexpr glm::vec4 BODY_A_COLOR{1.0f, 0.6f, 0.2f, 1.0f};
    constexpr glm::vec4 BODY_B_COLOR{0.4f, 1.0f, 0.4f, 1.0f};
    constexpr glm::vec4 ROPE_COLOR{1.0f, 1.0f, 0.3f, 1.0f};
    constexpr float AXIS_LENGTH = 0.5f;

    Render::ViewFamilyDebugDraws& debugDraws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    const auto& constraint = edit.Get<ConstraintComponent>();
    const Transform frame = ComputeWorldTransform(registry, edit.Primary());
    const glm::vec3 axis = frame.rotation * glm::vec3(0.0f, 1.0f, 0.0f);
    const entt::entity entityA = constraint.bodyA.Get(state, registry);
    const entt::entity entityB = constraint.bodyB.Get(state, registry);

    if (constraint.type == Physics::ConstraintType::Pulley) {
        if (registry.Has<RopeComponent>(edit.Primary())) { return result; }
        const glm::vec3 fixedA = frame.translation + frame.rotation * constraint.pulleyFixedA;
        const glm::vec3 fixedB = frame.translation + frame.rotation * constraint.pulleyFixedB;
        DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = fixedA, .end = fixedB, .color = ROPE_COLOR, .width = 0.02f});
        if (entityA != entt::null) {
            const Transform a = ComputeWorldTransform(registry, entityA);
            DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = a.translation + a.rotation * constraint.pulleyBodyPointA, .end = fixedA, .color = BODY_A_COLOR, .width = 0.02f});
        }
        if (entityB != entt::null) {
            const Transform b = ComputeWorldTransform(registry, entityB);
            DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = b.translation + b.rotation * constraint.pulleyBodyPointB, .end = fixedB, .color = BODY_B_COLOR, .width = 0.02f});
        }
        return result;
    }

    if (constraint.type == Physics::ConstraintType::Distance) {
        const glm::vec3 end = frame.translation + frame.rotation * constraint.distanceEnd;
        DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = frame.translation, .end = end, .color = ROPE_COLOR, .width = 0.02f});
        if (entityA != entt::null) {
            DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = frame.translation, .end = ComputeWorldTransform(registry, entityA).translation, .color = BODY_A_COLOR, .width = 0.02f});
        }
        if (entityB != entt::null) {
            DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = end, .end = ComputeWorldTransform(registry, entityB).translation, .color = BODY_B_COLOR, .width = 0.02f});
        }
        return result;
    }

    if (constraint.type == Physics::ConstraintType::Slider && constraint.bLimits) {
        DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = frame.translation + axis * constraint.limitMin, .end = frame.translation + axis * constraint.limitMax, .color = AXIS_COLOR, .width = 0.02f});
    }
    if (constraint.type != Physics::ConstraintType::Point) {
        DEBUG_ADD_ARROW(debugDraws.debugArrows, Render::DebugArrow{.start = frame.translation, .end = frame.translation + axis * AXIS_LENGTH, .color = AXIS_COLOR});
    }
    if (entityA != entt::null) {
        DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = frame.translation, .end = ComputeWorldTransform(registry, entityA).translation, .color = BODY_A_COLOR, .width = 0.02f});
    }
    if (entityB != entt::null) {
        DEBUG_ADD_LINE(debugDraws.debugLines, Core::DebugLine{.start = frame.translation, .end = ComputeWorldTransform(registry, entityB).translation, .color = BODY_B_COLOR, .width = 0.02f});
    }
    return result;
}
}
