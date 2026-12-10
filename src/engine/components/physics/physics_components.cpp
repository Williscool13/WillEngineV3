//
// Created by William on 2026-01-30.
//

#include "physics_components.h"

#include <imgui.h>
#include <glm/gtc/quaternion.hpp>

#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "engine/components/component_editor.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/core/registry.h"
#include "engine/editor/edit_widgets.h"
#include "engine/include/engine_context.h"
#include "physics/physics_world.h"

namespace Engine
{
// Tick-to-tick physics deltas are tiny, so normalized lerp is visually identical to slerp without the trig
static glm::quat NlerpPose(const glm::quat& a, glm::quat b, float t)
{
    if (glm::dot(a, b) < 0.0f) { b = -b; }
    return glm::normalize(glm::lerp(a, b, t));
}

void Component::InterpolatedPose(const DynamicPhysicsBodyRuntime& physics, float alpha, glm::vec3& outTranslation, glm::quat& outRotation)
{
    if (physics.previousPosition == physics.currentPosition && physics.previousRotation == physics.currentRotation) {
        outTranslation = physics.currentPosition;
        outRotation = physics.currentRotation;
        return;
    }
    outTranslation = glm::mix(physics.previousPosition, physics.currentPosition, alpha);
    outRotation = NlerpPose(physics.previousRotation, physics.currentRotation, alpha);
}

Transform Component::ComputeInterpolatedWorldTransform(const Engine::SystemRegistry& registry, entt::entity entity, float alpha)
{
    const auto& local = registry.Get<TransformComponent>(entity);
    if (const auto* physics = registry.TryGet<DynamicPhysicsBodyRuntime>(entity)) {
        Transform pose{local.translation, local.rotation, local.scale};
        InterpolatedPose(*physics, alpha, pose.translation, pose.rotation);
        return pose;
    }
    const auto* node = registry.TryGet<HierarchyComponent>(entity);
    if (!node || node->parent == entt::null || !registry.Valid(node->parent)) {
        return {local.translation, local.rotation, local.scale};
    }
    return ComposeWorldTransform(ComputeInterpolatedWorldTransform(registry, node->parent, alpha), local);
}

Engine::ComponentEditorResult Component::ConveyorComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    bool open = ImGui::CollapsingHeader("Conveyor", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    bool remove = ImGui::SmallButton("X##deleteconveyor");
    ImGui::PopStyleColor();

    if (open) {
        static constexpr const char* MODE_LABELS[] = {"Linear", "Circular"};
        EditWidgets::Checkbox(edit, "Enabled##conveyor", &ConveyorComponent::bEnabled);
        EditWidgets::Combo(edit, "Mode##conveyor", &ConveyorComponent::mode, MODE_LABELS, 2);
        EditWidgets::DragFloat(edit, "Speed##conveyor", &ConveyorComponent::speed, 0.05f, 0.0f, 0.0f, "%.2f m/s");
        if (edit.Get<ConveyorComponent>().mode == Mode::Linear) {
            EditWidgets::DragFloat3(edit, "Direction##conveyor", &ConveyorComponent::direction, 0.01f);
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Local space; normalized when applied."); }
        }
        else {
            EditWidgets::DragFloat3(edit, "Axis##conveyor", &ConveyorComponent::axis, 0.01f);
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Local space, through the entity origin. Positive speed turns counter-clockwise seen from the axis tip."); }
            EditWidgets::DragFloat(edit, "Reference Radius##conveyor", &ConveyorComponent::referenceRadius, 0.05f, 0.01f, 10000.0f, "%.2f m");
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Speed is measured at this distance from the axis; the surface turns rigidly, so it runs faster outside and slower inside."); }
        }
    }

    return {.bRequestRemoval = remove};
}

void Component::DynamicPhysicsBodyRuntime::SerializeRuntime(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity, Core::TextWriter& w)
{
    const auto* body = registry.TryGet<PhysicsBodyRuntime>(entity);
    if (!body || !body->bodyID.IsValid()) { return; }
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    w.Key("linearVelocity", physics.GetLinearVelocity(body->bodyID));
    w.Key("angularVelocity", physics.GetAngularVelocity(body->bodyID));
    w.Key("awake", physics.IsAwake(body->bodyID));
}

void Component::DynamicPhysicsBodyRuntime::DeserializeRuntime(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Core::TextReader& r)
{
    if (r.Has("linearVelocity")) {
        registry.Set<SetVelocityRequest>(entity, SetVelocityRequest{.linearVelocity = r.Vec3("linearVelocity"), .angularVelocity = r.Vec3("angularVelocity")});
    }
    if (!r.Bool("awake", true)) { registry.Set<PhysicsSleepRequest>(entity); }
}
}
