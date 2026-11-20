//
// Created by William on 2026-11-19.
//

#include "skinned_mesh_component.h"

#include "imgui.h"

#include "assets/resources/model/skinned_model.h"
#include "engine/asset_loader.h"
#include "engine/engine_api.h"
#include "engine/editor/edit_context.h"
#include "engine/editor/editor_materials.h"
#include "engine/include/engine_context.h"
#include "engine/systems/command_queue.h"

namespace Engine::Component
{
Assets::MaterialID SkinnedMeshComponent::GetMaterialOverride(uint32_t slot) const
{
    for (const MaterialOverride& entry : materialOverrides) {
        if (entry.slot == slot) { return entry.id; }
    }
    return Assets::MaterialID::INVALID;
}

void SkinnedMeshComponent::SetMaterialOverride(uint32_t slot, Assets::MaterialID id)
{
    for (size_t i = 0; i < materialOverrides.Size(); ++i) {
        if (materialOverrides[i].slot == slot) {
            if (id.IsValid()) { materialOverrides[i].id = id; }
            else { materialOverrides.SwapRemove(i); }
            return;
        }
    }
    if (id.IsValid() && materialOverrides.Size() < MAX_MATERIAL_OVERRIDES) { materialOverrides.PushBack({slot, id}); }
}

Engine::ComponentEditorResult SkinnedMeshComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    const bool bOpen = ImGui::CollapsingHeader("Skinned Mesh", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    const bool bRemove = ImGui::SmallButton("X##deleteskinnedmesh");
    ImGui::PopStyleColor();
    if (!bOpen) { return {.bRequestRemoval = bRemove}; }

    const SkinnedMeshComponent& component = edit.Get<SkinnedMeshComponent>();
    const auto* meta = component.modelId.IsValid() ? registry.Assets().GetSkinnedModelMetadata(component.modelId) : nullptr;
    const char* modelPreview = edit.IsMixed(&SkinnedMeshComponent::modelId) ? "--" : meta ? meta->name.c_str() : "";
    if (ImGui::BeginCombo("Model", modelPreview, ImGuiComboFlags_HeightLarge)) {
        for (const auto& [key, entry] : registry.Assets().GetSkinnedModelCache()) {
            if (ImGui::Selectable(entry.name.c_str(), key == component.modelId) && key != component.modelId) {
                edit.Modify<SkinnedMeshComponent>([key](SkinnedMeshComponent& c) {
                    c.modelId = key;
                    c.materialOverrides.Clear();
                });
            }
        }
        ImGui::EndCombo();
    }

    const auto* run = registry.TryGet<SkinnedMeshRuntime>(edit.Primary());
    const Assets::SkinnedModel* model = run && run->model.IsValid() ? registry.Assets().GetSkinnedModel(run->model) : nullptr;
    if (!model || model->modelLoadState != Assets::SkinnedModel::ModelLoadState::Loaded) {
        if (component.modelId.IsValid()) { ImGui::TextDisabled("Loading model..."); }
        return {.bRequestRemoval = bRemove};
    }

    const Core::HeapArray<Assets::Material>& materials = model->modelData.materials;
    if (materials.Size() > 0 && ImGui::TreeNodeEx("Material Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (uint32_t slot = 0; slot < materials.Size(); ++slot) {
            ImGui::PushID(static_cast<int>(slot));
            const Assets::MaterialID current = component.GetMaterialOverride(slot);
            ImGui::Text("%s", materials[slot].name.IsEmpty() ? Core::InlineString<32>::Format("Material %u", slot).c_str() : materials[slot].name.c_str());
            ImGui::SameLine();
            if (Engine::BeginMaterialCombo(ctx, state, registry, "##override", current, "__synthesized__")) {
                Assets::MaterialID pending = current;
                if (ImGui::Selectable("__synthesized__", !current.IsValid())) { pending = Assets::MaterialID::INVALID; }
                const Assets::MaterialID picked = Engine::DrawMaterialSelector(ctx, state, registry, state->editor.materialSelector, current);
                if (picked.IsValid()) { pending = picked; }
                ImGui::EndCombo();
                if (pending != current) {
                    edit.Modify<SkinnedMeshComponent>([slot, pending](SkinnedMeshComponent& c) { c.SetMaterialOverride(slot, pending); });
                }
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    return {.bRequestRemoval = bRemove};
}

bool AnimatorComponent::CanAdd(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity)
{
    return registry.Has<SkinnedMeshComponent>(entity);
}

Engine::ComponentEditorResult AnimatorComponent::DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name)
{
    const bool bOpen = ImGui::CollapsingHeader("Animator", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10.f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    const bool bRemove = ImGui::SmallButton("X##deleteanimator");
    ImGui::PopStyleColor();
    if (!bOpen) { return {.bRequestRemoval = bRemove}; }

    const AnimatorComponent& component = edit.Get<AnimatorComponent>();
    const auto* run = registry.TryGet<SkinnedMeshRuntime>(edit.Primary());
    const Assets::SkinnedModel* model = run && run->model.IsValid() ? registry.Assets().GetSkinnedModel(run->model) : nullptr;
    const bool bLoaded = model && model->modelLoadState == Assets::SkinnedModel::ModelLoadState::Loaded;
    Core::InlineString<80> preview{component.clip.c_str()};
    if (edit.IsMixed(&AnimatorComponent::clip)) { preview = Core::InlineString<80>{"--"}; }
    else if (component.clip.IsEmpty() && bLoaded && model->skin.clips.Size() > 0) { preview = Core::InlineString<80>::Format("(first) %s", model->skin.clips[0].name); }
    if (ImGui::BeginCombo("Clip", preview.c_str())) {
        if (bLoaded) {
            for (const Assets::AnimationClip& clip : model->skin.clips) {
                const Core::InlineString<64> clipName{clip.name};
                if (ImGui::Selectable(clipName.c_str(), clipName == component.clip) && clipName != component.clip) {
                    edit.Modify<AnimatorComponent>([clipName](AnimatorComponent& c) { c.clip = clipName; });
                }
            }
        }
        ImGui::EndCombo();
    }

    float speed = component.speed;
    if (ImGui::DragFloat("Speed", &speed, 0.01f)) { edit.PreviewSet(&AnimatorComponent::speed, speed); }
    if (ImGui::IsItemDeactivatedAfterEdit()) { edit.Commit<AnimatorComponent>(); }
    float startTime = component.startTime;
    if (ImGui::DragFloat("Start Time", &startTime, 0.01f)) { edit.PreviewSet(&AnimatorComponent::startTime, startTime); }
    if (ImGui::IsItemDeactivatedAfterEdit()) { edit.Commit<AnimatorComponent>(); }
    bool bLoop = component.bLoop;
    if (ImGui::Checkbox("Loop", &bLoop)) { edit.Set(&AnimatorComponent::bLoop, bLoop); }
    bool bPlayOnStart = component.bPlayOnStart;
    if (ImGui::Checkbox("Play On Start", &bPlayOnStart)) { edit.Set(&AnimatorComponent::bPlayOnStart, bPlayOnStart); }
    bool bPaused = component.bPaused;
    if (ImGui::Checkbox("Paused", &bPaused)) { edit.Set(&AnimatorComponent::bPaused, bPaused); }
    return {.bRequestRemoval = bRemove};
}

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
