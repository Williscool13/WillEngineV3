//
// Created by William on 2026-02-08.
//

#include "core_components.h"

#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>
#include <ImGuizmo.h>

#include "core/math/euler.h"
#include "engine/engine_api.h"

#include "engine/components/component_editor.h"
#include "engine/editor/editor_gizmo_helpers.h"
#include "engine/editor/editor_multi_edit.h"
#include "engine/editor/edit_widgets.h"
#include "engine/editor/mobility_assign.h"
#include "engine/components/render_components.h"
#include "engine/systems/render_systems.h"
#include "engine/systems/scene_system.h"


void Engine::Component::TransformComponent::OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Set<MultiframeDirtyRequest>(entity);
    registry.Set<WorldTransformRuntime>(entity);
    registry.Set<RenderWorldTransformRuntime>(entity);
    registry.Set<DirtyTransformRequest>(entity);
}

void Engine::Component::TransformComponent::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<MultiframeDirtyRequest>(entity);
    registry.Remove<WorldTransformRuntime>(entity);
    registry.Remove<RenderWorldTransformRuntime>(entity);
    registry.Remove<RenderTransformDirtyRequest>(entity);
}

Transform Engine::Component::ComputeWorldTransform(const Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto& local = registry.Get<TransformComponent>(entity);
    const auto* node = registry.TryGet<HierarchyComponent>(entity);
    if (!node || node->parent == entt::null || !registry.Valid(node->parent)) {
        return {local.translation, local.rotation, local.scale};
    }
    return ComposeWorldTransform(ComputeWorldTransform(registry, node->parent), local);
}

void Engine::Component::TransformComponent::OnEditPreview(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Set<DirtyTransformRequest>(entity);
}

void Engine::Component::TransformComponent::OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Set<DirtyTransformRequest>(entity);
    Engine::EvaluateInstanceRenderState(state, entity, registry);
}

void Engine::Component::HierarchyComponent::OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    auto& node = registry.GetMut<HierarchyComponent>(entity);
    entt::entity parent = FindEntity(state, node.parentStableId, registry);
    for (entt::entity e = parent; e != entt::null;) {
        if (e == entity) {
            parent = entt::null;
            break;
        }
        const auto* ancestor = registry.TryGet<HierarchyComponent>(e);
        e = ancestor && registry.Valid(ancestor->parent) ? ancestor->parent : entt::null;
    }
    node.parent = parent;
    registry.Set<DirtyTransformRequest>(entity);
    state->bHierarchyOrderDirty = true;
}

namespace Engine
{
Engine::ComponentEditorResult Component::TransformComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    Engine::TransformExpressionState& expr = state->editor.transformExpression;
    TransformComponent component = edit.Get<TransformComponent>();
    if (expr.field != 0 && (edit.IsMulti() || expr.entity != edit.Primary())) {
        expr.field = 0;
    }
    bool open = ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    const float headerAvail = ImGui::GetContentRegionAvail().x;
    ImGui::SameLine(headerAvail - 10.f - ImGui::CalcTextSize("(?)").x - ImGui::GetStyle().ItemSpacing.x);
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Double-click or Ctrl+click a field to type an expression:\n"
                          "  5          set to 5\n"
                          "  x+1        current value plus 1\n"
                          "  *2  or  /2   scale the current value\n"
                          "  2*x+1      scale then offset\n"
                          "  x+R(-1,1)  random float in [a,b)\n"
                          "Terms: number, x (current), R(a,b); + - * / with precedence, ( ), unary -");
    }
    ImGui::SameLine(headerAvail - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    bool remove = ImGui::SmallButton("X##deletetransform");
    ImGui::PopStyleColor();

    if (!open) { return {.bRequestRemoval = remove}; }

    bool dirty = false;
    bool bReleased = false;

    const float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float outerSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float frameRounding = ImGui::GetStyle().FrameRounding;
    const float labelColW = ImGui::CalcTextSize("Translation").x + outerSpacing * 3.0f;
    const float fieldW = (ImGui::GetContentRegionAvail().x - labelColW - innerSpacing * 2.0f) / 3.0f;
    const float fieldH = ImGui::GetFrameHeight();

    constexpr float stripW = 4.0f;

    auto drawXYZ = [&](const char* idX, const char* idY, const char* idZ, float* v, float speed) -> bool {
        bool c = false;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        auto drawField = [&](const char* id, float* val, ImU32 strip) -> bool {
            ImGui::SetNextItemWidth(fieldW);
            const ImGuiID fieldId = ImGui::GetID(id);
            bool changed = false;
            if (expr.field == fieldId) {
                if (expr.bFocus) {
                    ImGui::SetKeyboardFocusHere();
                    expr.bFocus = false;
                }
                ImGui::PushID(id);
                const bool bEnter = ImGui::InputText("##expr", expr.buffer, sizeof(expr.buffer), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                const bool bDone = bEnter || ImGui::IsItemDeactivated();
                ImGui::PopID();
                if (bDone) {
                    float v;
                    if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && MultiEdit::EvaluateFloatField(expr.buffer, *val, 0, v) && v != *val) {
                        *val = v;
                        changed = true;
                        bReleased = true;
                    }
                    expr.field = 0;
                }
            }
            else {
                changed = ImGui::DragFloat(id, val, speed, 0, 0, "%.2f", ImGuiSliderFlags_NoInput);
                bReleased |= ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered() && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || (ImGui::GetIO().KeyCtrl && ImGui::IsItemClicked(ImGuiMouseButton_Left)))) {
                    expr.field = fieldId;
                    expr.entity = edit.Primary();
                    expr.bFocus = true;
                    const auto text = Core::InlineString<64>::Format("%g", *val);
                    memcpy(expr.buffer, text.c_str(), text.Size() + 1);
                }
            }
            ImVec2 p = ImGui::GetItemRectMin();
            dl->AddRectFilled(p, {p.x + stripW, p.y + fieldH}, strip, frameRounding, ImDrawFlags_RoundCornersLeft);
            return changed;
        };

        c |= drawField(idX, v + 0, Editor::COLOR_AXIS_X);
        ImGui::SameLine(0, innerSpacing);
        c |= drawField(idY, v + 1, Editor::COLOR_AXIS_Y);
        ImGui::SameLine(0, innerSpacing);
        c |= drawField(idZ, v + 2, Editor::COLOR_AXIS_Z);
        return c;
    };

    static constexpr const char* MOBILITY_LABELS[] = {"Static", "Movable"};
    const bool bMobilityMixed = edit.IsMixed(&TransformComponent::mobility);
    const bool bOverridden = component.bMobilityLocked || edit.IsMixed(&TransformComponent::bMobilityLocked);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Mobility");
    ImGui::SameLine(0.0f, innerSpacing);
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Static objects bake into shadow maps and probes and cannot move during play. Movable objects never bake.\nAssign Mobility (Lighting > Authoring) sets it automatically. Picking one here overrides that (green); R clears the override.");
    }
    ImGui::SameLine(labelColW);
    const float resetW = bOverridden ? ImGui::CalcTextSize("R").x + ImGui::GetStyle().FramePadding.x * 2.0f + innerSpacing : 0.0f;
    const float mobilityW = (ImGui::GetContentRegionAvail().x - resetW) / 2.0f;
    const ImVec4 activeColor = bOverridden ? ImVec4(0.2f, 0.55f, 0.25f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
    const bool bMovesAtRuntime = !edit.IsMulti() && IsMovedAtRuntime(ctx, state, registry, edit.Primary());
    for (int32_t i = 0; i < 2; ++i) {
        const Mobility option = static_cast<Mobility>(i);
        const bool bActive = !bMobilityMixed && component.mobility == option;
        const bool bForbidden = option == Mobility::Static && bMovesAtRuntime;
        if (i > 0) { ImGui::SameLine(0.0f, 0.0f); }
        if (bActive) { ImGui::PushStyleColor(ImGuiCol_Button, activeColor); }
        ImGui::BeginDisabled(bForbidden);
        if (ImGui::Button(MOBILITY_LABELS[i], ImVec2(mobilityW, 0.0f)) && !(bActive && component.bMobilityLocked)) {
            edit.Set(&TransformComponent::mobility, option);
            edit.Set(&TransformComponent::bMobilityLocked, true);
        }
        ImGui::EndDisabled();
        if (bForbidden && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Moved at runtime (a kinematic or dynamic body, a mover, or a moving parent), so it is always Movable");
        }
        if (bActive) { ImGui::PopStyleColor(); }
    }
    if (bOverridden) {
        ImGui::SameLine(0.0f, innerSpacing);
        if (ImGui::Button("R##mobility")) {
            edit.Set(&TransformComponent::bMobilityLocked, false);
            if (!edit.IsMulti()) {
                edit.Set(&TransformComponent::mobility, IsMovedAtRuntime(ctx, state, registry, edit.Primary()) ? Mobility::Movable : Mobility::Static);
            }
        }
        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Clear the override; Assign Mobility decides again"); }
    }

    // Translation
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Translation");
    ImGui::SameLine(labelColW);
    dirty |= drawXYZ("##tx", "##ty", "##tz", &component.translation.x, 0.1f);

    // Rotation
    const bool bHintValid = state->editor.rotationHintEntity == edit.Primary() && glm::abs(glm::dot(state->editor.rotationHint, component.rotation)) > 0.99999f;
    glm::vec3 eulerDegrees = bHintValid ? state->editor.rotationHintDegrees : Core::Math::EulerDegrees(component.rotation);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Rotation");
    ImGui::SameLine(labelColW);
    if (drawXYZ("##rx", "##ry", "##rz", &eulerDegrees.x, 0.5f)) {
        component.rotation = glm::quat(glm::radians(eulerDegrees));
        state->editor.rotationHintEntity = edit.Primary();
        state->editor.rotationHint = component.rotation;
        state->editor.rotationHintDegrees = eulerDegrees;
        dirty = true;
    }

    // Scale
    glm::vec3 prevScale = component.scale;
    if (ImGui::Checkbox("##uniform", &state->editor.bUniformScaleMode)) {
        if (state->editor.bUniformScaleMode) {
            float uniform = glm::max(glm::max(component.scale.x, component.scale.y), component.scale.z);
            component.scale = glm::vec3(uniform);
        }
        dirty = true;
    }
    ImGui::SameLine(0, outerSpacing);
    ImGui::TextUnformatted("Scale");
    ImGui::SameLine(labelColW);
    dirty |= drawXYZ("##sx", "##sy", "##sz", &component.scale.x, 0.01f);

    if (dirty && state->editor.bUniformScaleMode) {
        if (component.scale.x != prevScale.x) {
            component.scale = glm::vec3(component.scale.x);
        }
        else if (component.scale.y != prevScale.y) {
            component.scale = glm::vec3(component.scale.y);
        }
        else if (component.scale.z != prevScale.z) {
            component.scale = glm::vec3(component.scale.z);
        }
    }

    if (dirty) {
        edit.Preview<TransformComponent>([&component](TransformComponent& c) {
            c.translation = component.translation;
            c.rotation = component.rotation;
            c.scale = component.scale;
        });
    }
    if (bReleased) {
        edit.Commit<TransformComponent>();
    }

    return {.bRequestRemoval = remove};
}
}
