//
// Created by William on 2026-11-08.
//

#include "open_assets.h"

#include <algorithm>

#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "engine/engine_api.h"
#include "engine/material_manager.h"
#include "engine/components/camera_components.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/core_components.h"
#include "engine/include/engine_context.h"
#include "engine/resources/prefab/prefab_format.h"
#include "engine/systems/scene_system.h"
#include "engine/toast/toast.h"
#include "platform/file_utils.h"

namespace Engine
{
static constexpr float POLL_SECONDS = 0.25f;

static OpenAsset* FindOpenAsset(EngineState* state, OpenAssetKind kind, uint64_t id)
{
    for (OpenAsset& asset : state->editor.openAssets) {
        if (asset.kind == kind && asset.id == id) { return &asset; }
    }
    return nullptr;
}

static void ReadPrefabBody(Core::TlsfAllocator* scratch, OpenAsset& asset)
{
    asset.body.Clear();
    if (auto prefab = ReadWPrefab(asset.path.c_str(), scratch)) {
        asset.body.Append(prefab->body.Data(), prefab->body.Data() + prefab->body.Size());
    }
}

static void AddOpenAsset(EngineContext* ctx, EngineState* state, OpenAssetKind kind, uint64_t id, const Core::Path& path)
{
    OpenAsset asset{};
    asset.kind = kind;
    asset.id = id;
    asset.path = path;
    asset.writeTime = Platform::GetFileWriteTime(path.c_str());
    asset.pendingWriteTime = asset.writeTime;
    if (kind == OpenAssetKind::Prefab) {
        asset.body = Core::Vector<std::byte>(state->allocator, Core::AllocTag::EngineState);
        ReadPrefabBody(&ctx->memoryManager->AssetsScratch(), asset);
    }
    state->editor.openAssets.PushBack(std::move(asset));
}

static const Core::Path* CurrentPath(EngineState* state, SystemRegistry& registry, OpenAssetKind kind, uint64_t id)
{
    switch (kind) {
        case OpenAssetKind::Scene: {
            const bool bLoaded = std::ranges::any_of(state->editor.loadedScenes, [id](const RuntimeSceneMetadata& m) { return m.sceneId.id == id; });
            const auto* meta = bLoaded ? registry.Assets().GetSceneMetadata(StringID{id}) : nullptr;
            return meta && !meta->bUnsaved && !meta->source.IsEmpty() ? &meta->source : nullptr;
        }
        case OpenAssetKind::Prefab: {
            const auto* meta = registry.Assets().GetPrefabMetadata(StringID{id});
            return meta && !meta->source.IsEmpty() ? &meta->source : nullptr;
        }
        case OpenAssetKind::Material: {
            const MaterialManager& materials = registry.Service<MaterialManager>();
            const Assets::Material* mat = materials.IsUnsaved(Assets::MaterialID{id}) ? materials.GetMaterial(Assets::MaterialID{id}) : nullptr;
            return mat && !mat->sourcePath.IsEmpty() ? &mat->sourcePath : nullptr;
        }
    }
    return nullptr;
}

static void TrackOpenAssets(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    auto& assets = state->editor.openAssets;
    for (size_t i = assets.Size(); i-- > 0;) {
        const Core::Path* path = CurrentPath(state, registry, assets[i].kind, assets[i].id);
        if (!path || *path != assets[i].path) { assets.RemoveAt(i); }
    }
    for (const RuntimeSceneMetadata& loaded : state->editor.loadedScenes) {
        if (FindOpenAsset(state, OpenAssetKind::Scene, loaded.sceneId.id)) { continue; }
        if (const Core::Path* path = CurrentPath(state, registry, OpenAssetKind::Scene, loaded.sceneId.id)) { AddOpenAsset(ctx, state, OpenAssetKind::Scene, loaded.sceneId.id, *path); }
    }
    for (const auto& kv : registry.Assets().GetPrefabCache()) {
        if (FindOpenAsset(state, OpenAssetKind::Prefab, kv.key.id) || kv.value.source.IsEmpty()) { continue; }
        AddOpenAsset(ctx, state, OpenAssetKind::Prefab, kv.key.id, kv.value.source);
    }
    for (const Assets::MaterialID id : registry.Service<MaterialManager>().GetUnsavedMaterials()) {
        if (FindOpenAsset(state, OpenAssetKind::Material, id.id)) { continue; }
        if (const Core::Path* path = CurrentPath(state, registry, OpenAssetKind::Material, id.id)) { AddOpenAsset(ctx, state, OpenAssetKind::Material, id.id, *path); }
    }
}

static bool HasUnsavedEdits(EngineState* state, SystemRegistry& registry, const OpenAsset& asset)
{
    switch (asset.kind) {
        case OpenAssetKind::Scene: return state->editor.modifiedScenes.Contains(StringID{asset.id});
        case OpenAssetKind::Prefab: return IsEditingPrefab(state, registry) && state->editor.editingPrefabId.id == asset.id;
        case OpenAssetKind::Material: return true;
    }
    return false;
}

static void ReloadScene(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID sceneId)
{
    Core::InlineVector<StringID, 64> selection;
    for (const entt::entity entity : state->editor.selectedEntities) {
        const auto* stable = registry.TryGet<Component::StableIdComponent>(entity);
        if (stable && !selection.IsFull()) { selection.PushBack(stable->id); }
    }
    auto cameraView = registry.View<Component::EditorCameraTag, Component::TransformComponent>();
    const entt::entity camera = cameraView.front();
    const Component::TransformComponent cameraTransform = camera != entt::null ? cameraView.get<Component::TransformComponent>(camera) : Component::TransformComponent{};

    UnloadScene(ctx, state, registry, sceneId);
    const LoadSceneResult result = LoadSceneFromFile(ctx, state, registry, sceneId);

    if (camera != entt::null && registry.Valid(camera)) {
        auto& transform = registry.GetMut<Component::TransformComponent>(camera);
        transform.translation = cameraTransform.translation;
        transform.rotation = cameraTransform.rotation;
    }
    for (const StringID id : selection) {
        const entt::entity entity = FindEntity(state, id, registry);
        if (entity != entt::null) { state->editor.selectedEntities.PushBack(entity); }
    }
    state->editor.undo.Clear();

    if (result.bSuccess) {
        Toast(ctx, ToastLevel::Info, Core::InlineString<256>::Format("Reloaded '%s' from disk", result.sceneName.c_str()).c_str(), 3.0f);
    }
    else {
        Toast(ctx, ToastLevel::Error, Core::InlineString<256>::Format("Reloading '%s' from disk failed; it is unloaded, see the log", result.sceneName.c_str()).c_str(), 0.0f);
    }
}

static bool PropagatePrefab(EngineContext* ctx, EngineState* state, SystemRegistry& registry, OpenAsset& asset)
{
    auto prefab = ReadWPrefab(asset.path.c_str(), &ctx->memoryManager->AssetsScratch());
    if (!prefab) { return false; }
    const uint32_t updated = PropagatePrefabToInstances(ctx, state, registry, StringID{asset.id}, Core::TextReader(asset.body.Data(), asset.body.Size()), prefab->Body());
    asset.body.Clear();
    asset.body.Append(prefab->body.Data(), prefab->body.Data() + prefab->body.Size());
    Toast(ctx, ToastLevel::Info, Core::InlineString<256>::Format("Prefab '%s' changed on disk; %u loaded instances updated", prefab->header.name, updated).c_str(), 4.0f);
    return true;
}

void SyncOpenAssets(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    state->editor.openAssetPollTimer += state->timeFrame->deltaTime;
    if (state->editor.openAssetPollTimer < POLL_SECONDS) { return; }
    state->editor.openAssetPollTimer = 0.0f;

    TrackOpenAssets(ctx, state, registry);

    Core::InlineVector<StringID, MAX_LOADED_SCENES> scenesToReload;
    for (OpenAsset& asset : state->editor.openAssets) {
        const bool bUnsaved = HasUnsavedEdits(state, registry, asset);
        if (bUnsaved && !asset.lock.IsLocked()) { asset.lock.TryLock(asset.path); }
        if (!bUnsaved && asset.lock.IsLocked()) { asset.lock.Unlock(); }
        if (!bUnsaved) { asset.bConflictReported = false; }
        if (asset.kind == OpenAssetKind::Material) { continue; }

        const uint64_t writeTime = Platform::GetFileWriteTime(asset.path.c_str());
        if (writeTime == 0 || writeTime == asset.writeTime) { continue; }
        if (writeTime != asset.pendingWriteTime) {
            asset.pendingWriteTime = writeTime;
            continue;
        }

        const char* fileName = asset.path.Filename().data();
        if (bUnsaved) {
            if (!asset.bConflictReported) {
                Toast(ctx, ToastLevel::Error, Core::InlineString<256>::Format("%s changed on disk while you had unsaved edits; your edits are kept, and saving overwrites the disk version", fileName).c_str(), 0.0f);
                asset.bConflictReported = true;
            }
            asset.writeTime = writeTime;
            continue;
        }
        if (IsRunning(state)) {
            if (!asset.bDeferReported) {
                Toast(ctx, ToastLevel::Info, Core::InlineString<256>::Format("%s changed on disk; applying when you stop", fileName).c_str(), 4.0f);
                asset.bDeferReported = true;
            }
            continue;
        }
        const Platform::ScopedFileMapping probe(asset.path);
        if (!probe.data) { continue; }
        if (asset.kind == OpenAssetKind::Prefab && !PropagatePrefab(ctx, state, registry, asset)) { continue; }
        if (asset.kind == OpenAssetKind::Scene && scenesToReload.IsFull()) { continue; }
        asset.writeTime = writeTime;
        asset.bDeferReported = false;
        if (asset.kind == OpenAssetKind::Scene) { scenesToReload.PushBack(StringID{asset.id}); }
    }

    for (const StringID sceneId : scenesToReload) {
        ReloadScene(ctx, state, registry, sceneId);
    }
}

void BeginOpenAssetWrite(EngineState* state, OpenAssetKind kind, uint64_t id)
{
    if (OpenAsset* asset = FindOpenAsset(state, kind, id)) { asset->lock.Unlock(); }
}

void EndOpenAssetWrite(EngineState* state, OpenAssetKind kind, uint64_t id)
{
    OpenAsset* asset = FindOpenAsset(state, kind, id);
    if (!asset) { return; }
    asset->writeTime = Platform::GetFileWriteTime(asset->path.c_str());
    asset->pendingWriteTime = asset->writeTime;
    asset->bConflictReported = false;
    if (kind == OpenAssetKind::Prefab) { ReadPrefabBody(state->allocator, *asset); }
}

void ReleaseOpenAssetLock(EngineState* state, OpenAssetKind kind, uint64_t id)
{
    if (OpenAsset* asset = FindOpenAsset(state, kind, id)) { asset->lock.Unlock(); }
}
}
