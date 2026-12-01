//
// Created by William on 2026-11-09.
//

#include "rope_component.h"

#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "imgui.h"
#include "ImGuizmo.h"

#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "engine/engine_api.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/constraint_component.h"
#include "engine/editor/edit_context.h"
#include "engine/editor/editor_gizmo_helpers.h"
#include "engine/editor/reflected_inspector.h"
#include "render/interface/render_interface.h"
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
    if (run.tether.IsValid()) { registry.PushCommand({.type = CommandType::ConstraintDestroy, .payload = {.constraint = run.tether}}); }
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

ComponentEditorResult RopeComponent::DrawEditor(EngineContext* ctx, EngineState* state, SystemRegistry& registry, EditContext& edit, const char* name)
{
    const bool bOpen = ImGui::CollapsingHeader(name, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    const bool bRemove = ImGui::SmallButton(Core::InlineString<96>::Format("X##%s", name).c_str());
    ImGui::PopStyleColor();
    if (!bOpen) { return {.bRequestRemoval = bRemove}; }

    ImGui::PushID(name);
    DrawReflectedFields<RopeComponent>(ctx, state, registry, edit);

    static int32_t editIndex = -1;
    static entt::entity editEntity = entt::null;
    const entt::entity entity = edit.Primary();
    if (editEntity != entity || edit.IsMulti()) {
        editIndex = -1;
        editEntity = entity;
    }

    const RopeComponent before = edit.Get<RopeComponent>();
    RopeComponent rope = before;
    const Transform frame = ComputeWorldTransform(registry, entity);
    const auto* constraint = registry.TryGet<ConstraintComponent>(entity);
    const Vec3 end = frame.translation + frame.rotation * (constraint ? constraint->distanceEnd : Vec3(0.0f, -1.0f, 0.0f));
    const auto toLocal = [&frame](const Vec3& world) { return glm::inverse(frame.rotation) * (world - frame.translation); };
    const auto toWorld = [&frame](const Vec3& local) { return frame.translation + frame.rotation * local; };

    ImGui::SeparatorText("Initial Path");
    bool bCommit = false;
    int32_t removeIndex = -1;
    const auto count = static_cast<int32_t>(rope.initialPath.Size());
    for (int32_t i = 0; i < count; ++i) {
        ImGui::PushID(i);
        const bool bEditing = editIndex == i;
        ImGui::PushStyleColor(ImGuiCol_Button, bEditing ? Editor::BUTTON_EDITING : Editor::BUTTON_IDLE);
        ImGui::BeginDisabled(edit.IsMulti() || ((state->editor.bExclusiveGizmoActive || state->editor.bExclusiveGizmoActivePrev) && !bEditing));
        if (ImGui::SmallButton(bEditing ? "D" : "E")) { editIndex = bEditing ? -1 : i; }
        ImGui::EndDisabled();
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::DragFloat3("##point", &rope.initialPath[i].x, 0.01f);
        bCommit |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        if (ImGui::SmallButton("X")) { removeIndex = i; }
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    if (removeIndex >= 0) {
        rope.initialPath.RemoveAt(static_cast<size_t>(removeIndex));
        editIndex = editIndex == removeIndex ? -1 : editIndex - (editIndex > removeIndex ? 1 : 0);
        bCommit = true;
    }
    ImGui::BeginDisabled(rope.initialPath.IsFull());
    if (ImGui::Button("Add Point")) {
        const Vec3 last = rope.initialPath.IsEmpty() ? frame.translation : toWorld(rope.initialPath.Back());
        rope.initialPath.PushBack(toLocal(0.5f * (last + end)));
        bCommit = true;
    }
    ImGui::EndDisabled();

    const bool bClaim = editIndex >= 0 && editIndex < static_cast<int32_t>(rope.initialPath.Size()) && !state->editor.bExclusiveGizmoActive;
    if (bClaim) {
        const Render::RenderView& view = registry.Frame<Render::RenderView>();
        Mat4 point = glm::translate(Mat4(1.0f), toWorld(rope.initialPath[editIndex])) * glm::mat4_cast(frame.rotation);
        ImGuizmo::PushID(Editor::GizmoId::ROPE_PATH_POINT_BASE + editIndex);
        if (ImGuizmo::Manipulate(glm::value_ptr(view.currentViewData.view), glm::value_ptr(view.currentViewData.proj), ImGuizmo::TRANSLATE, ImGuizmo::LOCAL, glm::value_ptr(point))) {
            rope.initialPath[editIndex] = toLocal(Vec3(point[3]));
        }
        static bool bWasUsing = false;
        const bool bUsing = ImGuizmo::IsUsing();
        bCommit |= bWasUsing && !bUsing;
        bWasUsing = bUsing;
        ImGuizmo::PopID();
        state->editor.bExclusiveGizmoActive = true;
    }

    Render::ViewFamilyDebugDraws& debugDraws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    Vec3 previous = frame.translation;
    for (int32_t i = 0; i < static_cast<int32_t>(rope.initialPath.Size()); ++i) {
        const Vec3 world = toWorld(rope.initialPath[i]);
        DEBUG_ADD_SPHERE(debugDraws.debugSpheres, {world, 0.06f, i == editIndex ? Vec4(1.0f, 0.7f, 0.1f, 1.0f) : Vec4(0.3f, 1.0f, 0.5f, 1.0f)});
        DEBUG_ADD_LINE(debugDraws.debugLines, {previous, world, Vec4(1.0f, 0.8f, 0.2f, 1.0f), 0.02f});
        previous = world;
    }
    if (!rope.initialPath.IsEmpty()) { DEBUG_ADD_LINE(debugDraws.debugLines, {previous, end, Vec4(1.0f, 0.8f, 0.2f, 1.0f), 0.02f}); }

    edit.PreviewDiff(before, rope);
    if (bCommit) { edit.Commit<RopeComponent>(); }
    ImGui::PopID();
    return {.bRequestRemoval = bRemove};
}
}
