//
// Created by William on 2026-01-30.
//

#include "render_components.h"
#include "render/static_mesh_component.h"

#include <entt/entt.hpp>

#include "imgui.h"

#include "engine/include/engine_context.h"
#include "engine/asset_manager.h"
#include "engine/engine_api.h"
#include "engine/systems/render_systems.h"
#include "engine/editor/edit_widgets.h"

namespace Engine::Component
{
static void MirrorRenderFlags(Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto& flags = registry.Get<RenderFlagsComponent>(entity);
    registry.Set<RenderFlagsRuntime>(entity, RenderFlagsRuntime{
        .bVisible = flags.bVisible,
        .bDdgiContribute = flags.bDdgiContribute,
        .bMotionBlur = flags.bMotionBlur,
        .bAlphaCutout = flags.bAlphaCutout,
        .bEmissiveLight = flags.bEmissiveLight,
        .bCameraMotionBlur = flags.bCameraMotionBlur,
    });
}

void RenderFlagsComponent::OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    MirrorRenderFlags(registry, entity);
}

void RenderFlagsComponent::OnUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    MirrorRenderFlags(registry, entity);
    EvaluateInstanceRenderState(state, entity, registry);
}

void RenderFlagsComponent::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<RenderFlagsRuntime>(entity);
}

void RenderFlagsComponent::OnEditPreview(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    MirrorRenderFlags(registry, entity);
    EvaluateInstanceRenderState(state, entity, registry);
}

void RenderFlagsComponent::OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    MirrorRenderFlags(registry, entity);
    EvaluateInstanceRenderState(state, entity, registry);
}

bool DrawRenderFlagToggles(Engine::EditContext& edit, uint32_t toggles)
{
    ImGui::PushID("renderflags");
    if (toggles & RENDER_TOGGLE_VISIBLE) {
        EditWidgets::Checkbox(edit, "Visible", &RenderFlagsComponent::bVisible);
        ImGui::SameLine();
    }
    if (toggles & RENDER_TOGGLE_DDGI) {
        EditWidgets::Checkbox(edit, "DDGI Contribution", &RenderFlagsComponent::bDdgiContribute);
        ImGui::SameLine();
    }
    ImGui::NewLine();
    if (toggles & RENDER_TOGGLE_MOTION_BLUR) {
        EditWidgets::Checkbox(edit, "Motion Blur", &RenderFlagsComponent::bMotionBlur);
        ImGui::SameLine();
    }
    if (toggles & RENDER_TOGGLE_CAMERA_MOTION_BLUR) {
        EditWidgets::Checkbox(edit, "Camera Motion Blur", &RenderFlagsComponent::bCameraMotionBlur);
        ImGui::SameLine();
    }
    ImGui::NewLine();
    if (toggles & RENDER_TOGGLE_ALPHA_CUTOUT) {
        EditWidgets::Checkbox(edit, "Alpha Cutout", &RenderFlagsComponent::bAlphaCutout);
        ImGui::SameLine();
    }
    bool bEmissiveChanged = false;
    if (toggles & RENDER_TOGGLE_EMISSIVE) {
        bEmissiveChanged = EditWidgets::Checkbox(edit, "Emissive Light", &RenderFlagsComponent::bEmissiveLight);
        ImGui::SameLine();
    }
    ImGui::NewLine();
    ImGui::PopID();
    return bEmissiveChanged;
}

void MeshRuntime::OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    if (const auto* stable = registry.TryGet<StableIdComponent>(entity)) {
        registry.GetMut<MeshRuntime>(entity).stableId = stable->id.id;
    }
    else if (const auto* proxy = registry.TryGet<StableIdProxyRuntime>(entity)) {
        registry.GetMut<MeshRuntime>(entity).stableId = proxy->id.id;
    }
}

void MeshRuntime::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    auto& runtime = registry.GetMut<MeshRuntime>(entity);

    registry.PushCommand({.type = CommandType::MeshRelease, .payload = {.meshRelease = {runtime.range.offset, runtime.range.count, runtime.modelRange.offset, runtime.modelRange.count, runtime.modelHandle, runtime.pendingModelHandle}}});
    runtime.range = {};
    runtime.modelRange = {};
    runtime.modelHandle = Assets::StaticModelHandle::INVALID;
    runtime.pendingModelHandle = Assets::StaticModelHandle::INVALID;
}
}
