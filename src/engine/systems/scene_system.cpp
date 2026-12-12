//
// Created by William on 2026-02-26.
//

#include "scene_system.h"

#include <tracy/Tracy.hpp>

#include <algorithm>
#include <chrono>
#include <limits>

#include <glm/gtx/matrix_decompose.hpp>

#include "core/containers/arena_array.h"
#include "core/containers/arena_fixed_vector.h"
#include "engine/asset_manager.h"
#include "engine/engine_api.h"
#include "utils/logging/log.h"
#include "engine/resources/scene/scene.h"
#include "engine/resources/prefab/prefab_format.h"
#include "engine/resources/scene/scene_format.h"
#include "core/serialization/text_parse.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "engine/components/camera_components.h"
#include "engine/components/common_components.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/core_components.h"
#include "engine/components/editor_components.h"
#include "engine/components/render/static_mesh_component.h"
#include "engine/components/render/static_mesh_primitive_component.h"
#include "engine/components/scene_components.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/physics_components.h"
#include "engine/systems/physics_system.h"
#include "engine/systems/runtime_save.h"
#include "engine/editor/mobility_assign.h"
#include "engine/editor/open_assets.h"
#include "platform/file_utils.h"
#include "platform/paths.h"

namespace Engine
{
Engine::Scene SaveScene(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID sceneId, SceneSaveFilter filter)
{
    ZoneScoped;
    Core::TlsfAllocator* alloc = &ctx->memoryManager->General();

    Engine::Scene outScene(alloc);
    Core::TextWriter w(outScene.content);

    w.Key("scene_id", sceneId.id);

    auto view = registry.View<Component::SceneRuntime>();
    const StringID prefabTypeId = TypeSID<Component::PrefabInstanceComponent>();

    const bool bSpawned = filter == SceneSaveFilter::Spawned;
    auto shouldSerialize = [&](entt::entity entity) {
        if (view.get<Component::SceneRuntime>(entity).sceneId != sceneId) { return false; }
        if (registry.Has<Component::DoNotSerializeTag>(entity) != bSpawned) { return false; }
        return !bSpawned || !registry.Has<Component::DoNotRuntimeSaveTag>(entity);
    };

    Core::Vector<entt::entity> ordered(alloc, Core::AllocTag::AssetManager);
    for (auto entity : view) {
        if (shouldSerialize(entity)) { ordered.PushBack(entity); }
    }
    outScene.entityCount = static_cast<uint32_t>(ordered.Size());
    if (outScene.entityCount == 0) {
        return outScene;
    }
    const auto stableId = [&](entt::entity entity) {
        const auto* id = registry.TryGet<Component::StableIdComponent>(entity);
        return id ? id->id.id : 0;
    };
    std::sort(ordered.begin(), ordered.end(), [&](entt::entity a, entt::entity b) {
        const uint64_t idA = stableId(a);
        const uint64_t idB = stableId(b);
        return idA != idB ? idA < idB : entt::to_integral(a) < entt::to_integral(b);
    });
    w.Count("entities", outScene.entityCount);

    // Cache prefab bodies per-prefab so we only read each file once
    Core::InlineMap<StringID, Engine::WPrefabData, 512> prefabCache;

    Core::Vector<std::byte> fragment(alloc, Core::AllocTag::AssetManager);
    for (const entt::entity entity : ordered) {
        const auto* prefabInst = registry.TryGet<Component::PrefabInstanceComponent>(entity);

        const Engine::WPrefabData* prefabRef = nullptr;
        if (prefabInst) {
            auto cacheIt = prefabCache.Find(prefabInst->prefabId);
            if (!cacheIt) {
                if (const auto* meta = registry.Assets().GetPrefabMetadata(prefabInst->prefabId)) {
                    auto prefabData = Engine::ReadWPrefab(meta->source.c_str(), alloc);
                    if (prefabData) {
                        cacheIt = &prefabCache.Emplace(prefabInst->prefabId, std::move(*prefabData));
                    }
                }
            }
            if (cacheIt) {
                prefabRef = cacheIt;
            }
        }

        w.BeginBlock("entity");
        for (Engine::ComponentEntry& entry : state->componentRegistry.registry) {
            if (!entry.has(ctx, state, registry, entity)) {
                continue;
            }

            fragment.Clear();
            Core::TextWriter fw(fragment);
            entry.serialize(ctx, state, registry, entity, fw);
            const std::string_view fragView(reinterpret_cast<const char*>(fragment.Data()), fragment.Size());

            if (prefabRef && entry.typeId != prefabTypeId) {
                auto s = Core::ShortString::Format("%llu", entry.typeId.id);
                const Core::TextReader prefabFrag = prefabRef->Body().Block(s.c_str());
                if (prefabFrag.IsValid() && prefabFrag.Span() == fragView) {
                    continue;
                }
            }

            w.BeginBlock(entry.typeId.id);
            w.Raw(fragment.Data(), fragment.Size());
            w.EndBlock();
        }
        if (bSpawned) {
            for (const Engine::RuntimeStateEntry& entry : state->componentRegistry.runtimeState) {
                if (!entry.has(ctx, state, registry, entity)) { continue; }
                w.BeginBlock(entry.typeId.id);
                entry.serialize(ctx, state, registry, entity, w);
                w.EndBlock();
            }
        }
        w.EndBlock();
    }

    return outScene;
}

static constexpr size_t MAX_PROFILED_COMPONENT_TYPES = 128;

static void LogDeserializeBreakdown(const Engine::ComponentRegistry& componentRegistry, uint32_t entityCount, uint64_t createNanos, const uint64_t* typeNanos, const uint32_t* typeHits)
{
    const size_t typeCount = std::min(componentRegistry.registry.Size(), MAX_PROFILED_COMPONENT_TYPES);

    size_t order[MAX_PROFILED_COMPONENT_TYPES];
    size_t used = 0;
    uint64_t total = 0;
    uint32_t blocks = 0;
    for (size_t i = 0; i < typeCount; ++i) {
        total += typeNanos[i];
        blocks += typeHits[i];
        if (typeHits[i] > 0) { order[used++] = i; }
    }
    std::sort(order, order + used, [&](size_t a, size_t b) { return typeNanos[a] > typeNanos[b]; });

    LOG_INFO(Engine, "Scene deserialize: {} entities, {} component blocks, {:.2f}ms in deserializers, {:.2f}ms in registry.create",
             entityCount, blocks, static_cast<double>(total) / 1e6, static_cast<double>(createNanos) / 1e6);
    for (size_t i = 0; i < used; ++i) {
        const size_t t = order[i];
        LOG_INFO(Engine, "  {:<34} {:>8} x {:>9.3f}ms", componentRegistry.registry[t].name, typeHits[t], static_cast<double>(typeNanos[t]) / 1e6);
    }
}

StringID LoadScene(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Core::TextReader& scene)
{
    ZoneScoped;
    auto sceneId = StringID(scene.U64("scene_id"));

    uint64_t typeNanos[MAX_PROFILED_COMPONENT_TYPES]{};
    uint32_t typeHits[MAX_PROFILED_COMPONENT_TYPES]{};
    uint32_t entityCount = 0;
    uint64_t createNanos = 0;

    scene.ForEachRecord("entities", [&](const Core::TextReader& entityReader) {
        const auto createStart = std::chrono::steady_clock::now();
        auto entity = registry.Create();
        createNanos += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - createStart).count();
        ++entityCount;

        entityReader.ForEachBlock([&](std::string_view opener, const Core::TextReader& compReader) {
            uint64_t typeId = 0;
            std::from_chars(opener.data(), opener.data() + opener.size(), typeId);
            const size_t* index = state->componentRegistry.registryMapping.Find(StringID{typeId});
            if (index == nullptr) {
                if (const size_t* stateIndex = state->componentRegistry.runtimeStateMapping.Find(StringID{typeId})) {
                    state->componentRegistry.runtimeState[*stateIndex].deserialize(ctx, state, registry, entity, compReader);
                    return;
                }
                LOG_WARN(Engine, "Scene component key {} matches no registered component; dropped on load", typeId);
                return;
            }

            const auto start = std::chrono::steady_clock::now();
            state->componentRegistry.registry[*index].deserialize(ctx, state, registry, entity, compReader);
            if (*index < MAX_PROFILED_COMPONENT_TYPES) {
                typeNanos[*index] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
                typeHits[*index]++;
            }
        });
        registry.Add<Component::SceneRuntime>(entity, sceneId);
    });

    LogDeserializeBreakdown(state->componentRegistry, entityCount, createNanos, typeNanos, typeHits);
    return sceneId;
}

Core::InlineVector<Engine::Scene, 8> SerializeAll(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<Engine::RuntimeSceneMetadata> loadedScenes)
{
    ZoneScoped;
    Core::InlineVector<Engine::Scene, 8> snapshots;
    for (int i = 0; i < loadedScenes.Size(); ++i) {
        auto& meta = loadedScenes[i];
        snapshots.PushBack(SaveScene(ctx, state, registry, meta.sceneId));
        LOG_INFO(Engine, "Saved scene snapshot '{}'", meta.sceneId.ToString());
    }
    return snapshots;
}

void DeserializeAll(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<Engine::Scene> snapshots)
{
    ZoneScoped;
    for (Engine::Scene& scene : snapshots) {
        StringID loadedId = LoadScene(ctx, state, registry, Core::TextReader(scene.content.Data(), scene.content.Size()));
        {
            ZoneScopedN("SortOrder");
            uint64_t maxSortOrder = 0;
            auto sortView = registry.View<Component::SceneRuntime, Engine::Mut<Component::StableIdComponent>>();
            for (auto entity : sortView) {
                if (sortView.get<Component::SceneRuntime>(entity).sceneId == loadedId) {
                    maxSortOrder = std::max(maxSortOrder, sortView.get<Component::StableIdComponent>(entity).sortOrder);
                }
            }
            // For those without a valid sort order
            for (auto entity : sortView) {
                if (sortView.get<Component::SceneRuntime>(entity).sceneId == loadedId) {
                    auto& stable = sortView.get<Component::StableIdComponent>(entity);
                    if (stable.sortOrder == 0) {
                        maxSortOrder += 1;
                        stable.sortOrder = maxSortOrder;
                    }
                }
            }
        }
        state->editor.loadedScenes.PushBack({loadedId});
        LOG_INFO(Engine, "Loaded scene snapshot '{}'", loadedId.ToString());
    }

    ResolvePrefabLoads(ctx, state, registry);
    ResolveHierarchyLinks(state, registry);
}

void UnloadScenes(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<StringID> scenes)
{
    ZoneScoped;
    for (const StringID sceneId : scenes) {
        UnloadScene(ctx, state, registry, sceneId);
        LOG_INFO(Engine, "Unloaded scene '{}'", sceneId.ToString());
    }
}

void UnloadScene(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID sceneId)
{
    ZoneScoped;
    auto view = registry.View<Component::SceneRuntime>();

    auto size = view.size();
    Core::ArenaVector<entt::entity> toDestroy{&ctx->gameplayArena.Get(), size};
    for (auto entity : view) {
        if (view.get<Component::SceneRuntime>(entity).sceneId == sceneId) {
            toDestroy.PushBack(entity);
        }
    }

    {
        ZoneScopedN("Destroy");
        for (entt::entity entity : toDestroy) {
            registry.Destroy(entity);
        }
    }

    state->editor.selectedEntities.Clear();
    state->editor.loadedScenes.RemoveFirstIf([sceneId](const Engine::RuntimeSceneMetadata& m) {
        return m.sceneId == sceneId;
    });
    state->editor.modifiedScenes.RemoveFirst(sceneId);
    ++state->editor.sceneEditGeneration;

    if (const auto* meta = registry.Assets().GetSceneMetadata(sceneId); meta && meta->bUnsaved) {
        ctx->rescan.bScenes = true;
    }
}

/**
 * @param ctx
 * @param path where to write
 * @param source the scene's own file, whose content version this one follows
 * @param sceneID
 * @param scene
 * @return false if the file could not be written
 */
static bool WriteSceneFile(Engine::EngineContext* ctx, const Core::Path& path, const Core::Path& source, StringID sceneID, const Engine::Scene& scene)
{
    uint64_t contentVersion = 1;
    if (Platform::FileExists(source)) {
        if (auto existing = Engine::ReadWSceneHeader(source)) {
            contentVersion = existing->contentVersion + 1;
        }
    }

    Engine::WSceneHeader sceneHeader{};
    sceneHeader.sceneId = sceneID.id;
    sceneHeader.contentVersion = contentVersion;
    sceneHeader.entityCount = scene.entityCount;

    Core::Vector<std::byte> out(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    Engine::WriteWSceneHeader(out, sceneHeader);
    out.Append(scene.content.Data(), scene.content.Data() + scene.content.Size());
    return Platform::WriteFile(path, out.Data(), out.Size());
}

#if WILL_EDITOR
void WriteRecoveryScenes(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (!ctx->bGameLoaded) {
        LOG_ERROR(Engine, "Recovery: game.dll is not loaded, scenes not written");
        return;
    }
    const auto& loadedScenes = state->editor.loadedScenes;
    const bool bRunning = IsRunning(state);
    if (bRunning && state->editor.pieSnapshot.Size() != loadedScenes.Size()) {
        LOG_ERROR(Engine, "Recovery: {} scenes loaded but the pre-run snapshot holds {}, scenes not written", loadedScenes.Size(), state->editor.pieSnapshot.Size());
        return;
    }

    const Core::Path folder = Platform::GetUserDataPath() / "recovery";
    Platform::CreateDirectories(folder);
    for (int i = 0; i < loadedScenes.Size(); ++i) {
        const StringID sceneId = loadedScenes[i].sceneId;
        const auto* cached = registry.Assets().GetSceneCache().Find(sceneId);
        if (!cached) { continue; }
        Engine::Scene live{};
        if (!bRunning) { live = SaveScene(ctx, state, registry, sceneId); }
        const Engine::Scene& scene = bRunning ? state->editor.pieSnapshot[i] : live;
        const Core::Path path = folder / Core::InlineString<160>::Format("%s.wscene", cached->sceneName.c_str()).c_str();
        if (WriteSceneFile(ctx, path, cached->source, sceneId, scene)) { LOG_CRITICAL(Engine, "Recovery: scene '{}' written to '{}'; copy it over '{}' to restore", cached->sceneName.c_str(), path.c_str(), cached->source.c_str()); }
        else { LOG_ERROR(Engine, "Recovery: failed to write '{}'", path.c_str()); }
    }
}
#endif

void SaveSceneToFile(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID sceneID)
{
    if (!ctx->bGameLoaded) {
        LOG_WARN(Engine, "Scene save refused: game.dll is not loaded, game components would be lost");
        return;
    }

    const auto* it = registry.Assets().GetSceneCache().Find(sceneID);
    if (!it) {
        LOG_ERROR(Engine, "Scene save refused: {} is not registered", sceneID.ToString());
        return;
    }
    const Core::Path path = it->source;
    assert(path.Extension() == ".wscene");

    Engine::Scene s = SaveScene(ctx, state, registry, sceneID); {
        auto camView = registry.View<Component::EditorCameraTag, Component::TransformComponent>();
        auto camEntity = camView.front();
        if (camEntity != entt::null) {
            const auto& transform = registry.Get<Component::TransformComponent>(camEntity);
            Core::TextWriter camWriter(s.content);
            camWriter.BeginBlock("editor_camera");
            camWriter.Key("translation", transform.translation);
            camWriter.Key("rotation", transform.rotation);
            camWriter.EndBlock();
        }
    }

    if (!WriteSceneFile(ctx, path, path, sceneID, s)) {
        Engine::Toast(ctx, Engine::ToastLevel::Error, Core::InlineString<256>::Format("Failed to write scene file '%s'", path.c_str()).c_str(), 0.0f);
        return;
    }

    registry.ServiceMut<Engine::AssetManager>().UpdateSceneCachePath(sceneID, path, s.entityCount);

    Engine::Toast(ctx, Engine::ToastLevel::Info, Core::InlineString<256>::Format("Saved scene '%s' to '%s'", it->sceneName.c_str(), path.c_str()).c_str(), 2.0f);
}

LoadSceneResult LoadSceneFromFile(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID sceneId)
{
    ZoneScoped;
    if (std::ranges::any_of(state->editor.loadedScenes, [&](const auto& m) { return m.sceneId == sceneId; })) {
        LOG_WARN(Engine, "Scene '{}' is already loaded", sceneId.ToString());
        return {false, sceneId, {}};
    }

    const auto& sceneCache = registry.Assets().GetSceneCache();
    const auto* it = sceneCache.Find(sceneId);
    if (!it) {
        LOG_ERROR(Engine, "Scene ID not found in registry");
        return {false, sceneId, {}};
    }

    const Core::InlineString<128> sceneName = it->sceneName;
    const Core::Path& path = it->source;
    Platform::ScopedFileMapping map(path);
    if (!map.data) {
        LOG_ERROR(Engine, "Failed to open scene file '{}'", path.c_str());
        return {false, sceneId, sceneName};
    }

    auto header = Engine::ReadWSceneHeader(map.data, map.size);
    if (!header) {
        LOG_ERROR(Engine, "Failed to read scene header from '{}'", path.c_str());
        return {false, sceneId, sceneName};
    }

    const Core::TextReader sceneReader(map.data + header->dataOffset, map.size - header->dataOffset);
    StringID loadedId = LoadScene(ctx, state, registry, sceneReader);
    assert(loadedId == sceneId && "Scene ID in file does not match registry key, file was likely saved with a mismatched ID");
    uint64_t maxSortOrder = 0; {
        ZoneScopedN("SortOrder");
        auto sortView = registry.View<Component::SceneRuntime, Engine::Mut<Component::StableIdComponent>>();
        for (auto entity : sortView) {
            if (sortView.get<Component::SceneRuntime>(entity).sceneId == loadedId) {
                maxSortOrder = std::max(maxSortOrder, sortView.get<Component::StableIdComponent>(entity).sortOrder);
            }
        }
        // For those without a valid sort order
        for (auto entity : sortView) {
            if (sortView.get<Component::SceneRuntime>(entity).sceneId == loadedId) {
                auto& stable = sortView.get<Component::StableIdComponent>(entity);
                if (stable.sortOrder == 0) {
                    maxSortOrder += 1;
                    stable.sortOrder = maxSortOrder;
                }
            }
        }
    }
    state->editor.loadedScenes.PushBack({loadedId});
    state->editor.modifiedScenes.RemoveFirst(loadedId);
    ++state->editor.sceneEditGeneration;

    ResolvePrefabLoads(ctx, state, registry);
    ResolveHierarchyLinks(state, registry);

    const Core::TextReader camReader = sceneReader.Block("editor_camera");
    if (camReader.IsValid()) {
        auto camView = registry.View<Component::EditorCameraTag, Component::TransformComponent>();
        auto camEntity = camView.front();
        if (camEntity != entt::null) {
            auto& transform = registry.GetMut<Component::TransformComponent>(camEntity);
            transform.translation = camReader.Vec3("translation", transform.translation);
            transform.rotation = camReader.Quat("rotation", transform.rotation);
        }
    }

    LOG_INFO(Engine, "Loaded scene '{}' from '{}'", sceneId.ToString(), path.c_str());
    return {true, sceneId, sceneName};
}

bool SaveSceneSlot(Engine::EngineState* state, int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= Engine::MAX_SCENE_SLOTS) { return false; }
    if (!state->scene.currentSceneId) {
        LOG_WARN(Engine, "Scene slot {}: no current scene to bind", slotIndex + 1);
        return false;
    }

    Engine::SceneSlot& slot = state->projectConfig.sceneSlots[slotIndex];
    slot.sceneId = state->scene.currentSceneId;
    Engine::WriteProjectConfig(state->projectConfig, state->allocator);

    LOG_INFO(Engine, "Scene slot {} bound to '{}'", slotIndex + 1, state->scene.currentSceneName.c_str());
    return true;
}

bool LoadSceneSlot(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, int slotIndex)
{
    ZoneScoped;
    if (slotIndex < 0 || slotIndex >= Engine::MAX_SCENE_SLOTS) { return false; }

    const Engine::SceneSlot& slot = state->projectConfig.sceneSlots[slotIndex];
    if (!slot.sceneId) {
        LOG_WARN(Engine, "Scene slot {} is empty", slotIndex + 1);
        return false;
    }
    if (!registry.Assets().GetSceneCache().Find(slot.sceneId)) {
        LOG_WARN(Engine, "Scene slot {} points at {}, which is no longer registered", slotIndex + 1, slot.sceneId.ToString());
        return false;
    }
    return LoadSceneExclusive(ctx, state, registry, slot.sceneId);
}

bool LoadSceneExclusive(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID sceneId)
{
    ZoneScoped;
    if (!registry.Assets().GetSceneCache().Find(sceneId)) { return false; }

    const bool bWasPlaying = IsPlaying(state);
    const bool bWasSimulating = IsSimulating(state);
    if (bWasPlaying) {
        PlayStop(ctx, state, registry);
    }
    if (bWasSimulating) {
        SimulateStop(ctx, state, registry);
    }

    Core::InlineVector<StringID, 8> scenesToUnload;
    for (const Engine::RuntimeSceneMetadata& scene : state->editor.loadedScenes) {
        scenesToUnload.PushBack(scene.sceneId);
    }
    UnloadScenes(ctx, state, registry, scenesToUnload);

    const LoadSceneResult result = LoadSceneFromFile(ctx, state, registry, sceneId);
    if (result.bSuccess) {
        state->scene.currentSceneId = result.sceneId;
        state->scene.currentSceneName = result.sceneName;
    }

    if (bWasPlaying) {
        PlayStart(ctx, state, registry, state->bRunUsesRuntimeScenes);
    }
    if (bWasSimulating) {
        SimulateStart(ctx, state, registry, state->bRunUsesRuntimeScenes);
    }
    return result.bSuccess;
}

Core::ArenaVector<entt::entity> SpawnModel(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Assets::ModelID modelId, const glm::vec3& offset)
{
    ZoneScoped;
    const Engine::IAssetLoader::CachedModelMetadata* cached = registry.Assets().GetModelMetadata(modelId);
    if (!cached) {
        LOG_ERROR(Engine, "SpawnModel: modelId {} not in asset registry", modelId.id);
        return {};
    }

    auto spawned = Core::ArenaVector<entt::entity>(&ctx->gameplayArena.Get(), 1);

    entt::entity entity = CreateSceneEntity(state, registry);

    if (cached->name.Size() > 0) {
        registry.GetMut<Component::NameComponent>(entity).name = cached->name;
    }

    auto& transform = registry.GetMut<Component::TransformComponent>(entity);
    transform.translation = offset;

    Component::StaticMeshComponent meshComp{};
    meshComp.modelId = modelId;
    registry.Add<Component::StaticMeshComponent>(entity, std::move(meshComp));

    spawned.PushBack(entity);
    state->bHierarchyOrderDirty = true;
    return spawned;
}

entt::entity SplitOffMeshPrimitive(Engine::EngineState* state, entt::entity parent, uint32_t primitiveOrdinal, const glm::mat4& nodeModelSpace, Engine::SystemRegistry& registry)
{
    const auto& parentComp = registry.Get<Component::StaticMeshComponent>(parent);

    entt::entity child = CreateSceneEntity(state, registry);
    registry.GetMut<Component::NameComponent>(child).name = Core::InlineString<128>::Format("Primitive %u", primitiveOrdinal);

    glm::vec3 scale, translation, skew;
    glm::quat rotation;
    glm::vec4 perspective;
    glm::decompose(nodeModelSpace, scale, rotation, translation, skew, perspective);
    auto& childTransform = registry.GetMut<Component::TransformComponent>(child);
    childTransform.translation = translation;
    childTransform.rotation = rotation;
    childTransform.scale = scale;

    auto& hierarchy = registry.Add<Component::HierarchyComponent>(child);
    hierarchy.parent = parent;
    hierarchy.parentStableId = registry.Get<Component::StableIdComponent>(parent).id;

    Component::StaticMeshPrimitiveComponent childMesh{};
    childMesh.modelId = parentComp.modelId;
    childMesh.primitiveOrdinal = primitiveOrdinal;
    registry.Add<Component::StaticMeshPrimitiveComponent>(child, childMesh);
    if (auto* parentFlags = registry.TryGet<Component::RenderFlagsComponent>(parent)) {
        registry.Set<Component::RenderFlagsComponent>(child, *parentFlags);
    }

    auto& parentOverrides = registry.GetOrAdd<Component::StaticMeshOverridesComponent>(parent);
    if (!parentOverrides.primitiveBlacklist.Contains(primitiveOrdinal) && parentOverrides.primitiveBlacklist.Size() < Component::StaticMeshOverridesComponent::MaxBlacklist) {
        parentOverrides.primitiveBlacklist.PushBack(primitiveOrdinal);
    }
    registry.Set<Component::StaticMeshLoadingFlag>(parent);

    state->bHierarchyOrderDirty = true;
    return child;
}

uint32_t SplitAllMeshPrimitives(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity parent)
{
    const auto* runtime = registry.TryGet<Component::MeshRuntime>(parent);
    if (!runtime || runtime->range.count == 0) {
        return 0;
    }
    const Assets::StaticModel* model = registry.Assets().GetModel(runtime->modelHandle);
    if (!model) {
        return 0;
    }
    const auto& nodes = model->modelData.nodes;
    const auto& meshes = model->modelData.meshes;
    const Assets::ModelID modelId = registry.Get<Component::StaticMeshComponent>(parent).modelId;
    const Component::RenderFlagsComponent parentFlags = registry.GetOrAdd<Component::RenderFlagsComponent>(parent);
    const Engine::InstanceStore::Range range = runtime->range;

    auto nodeEntities = Core::ArenaFixedVector<entt::entity>(&ctx->editorArena.Get(), std::max(nodes.Size(), size_t{1}));
    for (size_t n = 0; n < nodes.Size(); ++n) {
        nodeEntities.EmplaceBack(entt::entity{entt::null});
    }

    auto attach = [&](entt::entity child, entt::entity newParent) {
        auto& hierarchy = registry.Add<Component::HierarchyComponent>(child);
        hierarchy.parent = newParent;
        hierarchy.parentStableId = registry.Get<Component::StableIdComponent>(newParent).id;
    };

    auto ensureNodeEntity = [&](uint32_t nodeIndex) -> entt::entity {
        Core::InlineVector<uint32_t, 64> chain;
        uint32_t walk = nodeIndex;
        while (walk != ~0u && walk < nodes.Size() && nodeEntities[walk] == entt::null && chain.Size() < 64) {
            chain.PushBack(walk);
            walk = nodes[walk].parent;
        }
        entt::entity above = (walk != ~0u && walk < nodes.Size() && nodeEntities[walk] != entt::null) ? nodeEntities[walk] : parent;
        while (chain.Size() > 0) {
            const uint32_t n = chain.Back();
            chain.PopBack();
            entt::entity nodeEntity = CreateSceneEntity(state, registry);
            registry.GetMut<Component::NameComponent>(nodeEntity).name = nodes[n].name.Size() > 0 ? Core::InlineString<128>::Format("%s", nodes[n].name.c_str()) : Core::InlineString<128>::Format("Node %u", n);
            auto& nodeTransform = registry.GetMut<Component::TransformComponent>(nodeEntity);
            nodeTransform.translation = nodes[n].localTranslation;
            nodeTransform.rotation = nodes[n].localRotation;
            nodeTransform.scale = nodes[n].localScale;
            attach(nodeEntity, above);
            nodeEntities[n] = nodeEntity;
            above = nodeEntity;
        }
        return above;
    };

    for (uint32_t i = 0; i < range.count; ++i) {
        const Engine::InstanceSource source = registry.Service<Engine::InstanceStore>()[range.offset + i];
        if (source.sourceNodeIndex >= nodes.Size()) {
            continue;
        }
        const Assets::Material* material = registry.Service<Engine::MaterialManager>().GetMaterial(source.materialID);
        const bool bEmissive = material && material->props.emissiveFactor.w * glm::max(material->props.emissiveFactor.x, glm::max(material->props.emissiveFactor.y, material->props.emissiveFactor.z)) > 0.0f;

        const entt::entity nodeEntity = ensureNodeEntity(source.sourceNodeIndex);
        const uint32_t meshIndex = nodes[source.sourceNodeIndex].meshIndex;
        const bool bSinglePrimitive = meshIndex < meshes.Size() && meshes[meshIndex].primitiveProperties.Size() == 1;

        entt::entity child = nodeEntity;
        if (!bSinglePrimitive) {
            child = CreateSceneEntity(state, registry);
            registry.GetMut<Component::NameComponent>(child).name = Core::InlineString<128>::Format(bEmissive ? "Primitive %u Emissive" : "Primitive %u", source.modelPrimitiveOrdinal);
            attach(child, nodeEntity);
        }
        else if (bEmissive) {
            auto& name = registry.GetMut<Component::NameComponent>(child).name;
            name = Core::InlineString<128>::Format("%s Emissive", name.c_str());
        }

        Component::StaticMeshPrimitiveComponent childMesh{};
        childMesh.modelId = modelId;
        childMesh.primitiveOrdinal = source.modelPrimitiveOrdinal;
        if (material && !material->bSynthesized) {
            childMesh.materialOverride = source.materialID;
        }
        registry.Add<Component::StaticMeshPrimitiveComponent>(child, childMesh);

        Component::RenderFlagsComponent childFlags = parentFlags;
        childFlags.bEmissiveLight = bEmissive;
        registry.Set<Component::RenderFlagsComponent>(child, childFlags);
    }

    state->bHierarchyOrderDirty = true;
    return range.count;
}

uint64_t HighestSortOrderInScene(Engine::SystemRegistry& registry, StringID sceneId)
{
    uint64_t maxSortOrder = 0;
    auto view = registry.View<Component::SceneRuntime, Component::StableIdComponent>();
    for (auto entity : view) {
        if (view.get<Component::SceneRuntime>(entity).sceneId == sceneId) {
            maxSortOrder = std::max(maxSortOrder, view.get<Component::StableIdComponent>(entity).sortOrder);
        }
    }
    return maxSortOrder;
}

Core::InlineString<128> GenerateIncrementedName(Engine::SystemRegistry& registry, StringID sceneId, const Core::InlineString<128>& sourceName)
{
    const std::string_view src = sourceName.View();

    size_t digitsStart = src.size();
    while (digitsStart > 0 && std::isdigit(static_cast<unsigned char>(src[digitsStart - 1]))) {
        --digitsStart;
    }
    const std::string_view base = src.substr(0, digitsStart);

    uint32_t highest = 0;
    auto view = registry.View<Component::SceneRuntime, Component::NameComponent>();
    for (auto entity : view) {
        if (view.get<Component::SceneRuntime>(entity).sceneId != sceneId) { continue; }

        std::string_view name = view.get<Component::NameComponent>(entity).name.View();
        if (name.size() < base.size() || name.substr(0, base.size()) != base) { continue; }

        std::string_view rest = name.substr(base.size());
        if (rest.empty()) { continue; }

        bool allDigits = true;
        for (const char c : rest) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                allDigits = false;
                break;
            }
        }
        if (!allDigits) { continue; }

        uint32_t index = 0;
        for (const char c : rest) { index = index * 10 + static_cast<uint32_t>(c - '0'); }
        highest = std::max(highest, index);
    }

    return Core::InlineString<128>::Format("%.*s%u", static_cast<int>(base.size()), base.data(), highest + 1);
}

entt::entity CreateSceneEntity(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    entt::entity newEntity = registry.Create();
    registry.Add<Component::TransformComponent>(newEntity);
    registry.Add<Component::SceneRuntime>(newEntity, state->scene.currentSceneId);
    registry.Add<Component::StableIdComponent>(newEntity);
    registry.GetMut<Component::StableIdComponent>(newEntity).sortOrder = HighestSortOrderInScene(registry, state->scene.currentSceneId) + 1;
    registry.Add<Component::EntityFolderComponent>(newEntity);
    auto newName = fmt::format("New Entity {}", state->scene.newEntityNameTally++);
    registry.Add<Component::NameComponent>(newEntity, Core::InlineString<128>(newName.c_str()));
    LOG_TRACE(Engine, "Created new entity {}", entt::to_integral(newEntity));
    return newEntity;
}

entt::entity FindEntity(const Engine::EngineState* state, StringID stableId, Engine::SystemRegistry& registry)
{
    if (!stableId.IsValid()) { return entt::null; }
    const entt::entity* entity = state->stableIdToEntityMap.Find(stableId);
    return entity && registry.Valid(*entity) ? *entity : entt::null;
}

uint32_t FindStaticBodiesUnderMovers(Engine::EngineState* state, Core::Span<entt::entity> out, Engine::SystemRegistry& registry)
{
    uint32_t count = 0;
    for (auto [entity, desc, node] : registry.View<Component::PhysicsBodyDesc, Component::HierarchyComponent>().each()) {
        if (desc.motionType != Component::PhysicsMotionType::Static) { continue; }
        entt::entity ancestor = node.parent;
        for (int guard = 0; registry.Valid(ancestor) && guard < 1024; ++guard) {
            if (const auto* ancestorDesc = registry.TryGet<Component::PhysicsBodyDesc>(ancestor)) {
                if (ancestorDesc->motionType != Component::PhysicsMotionType::Static) {
                    if (count < out.Size()) { out[count] = entity; }
                    ++count;
                }
                break;
            }
            const auto* h = registry.TryGet<Component::HierarchyComponent>(ancestor);
            ancestor = h ? h->parent : entt::null;
        }
    }
    return count;
}

void ResolveHierarchyLinks(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    for (auto [entity, node] : registry.View<Engine::Mut<Component::HierarchyComponent>>().each()) {
        node.parent = FindEntity(state, node.parentStableId, registry);
    }
    state->bHierarchyOrderDirty = true;
}

void SetParent(Engine::EngineState* state, entt::entity child, entt::entity parent, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    if (child == parent || !registry.Valid(child) || !registry.Valid(parent)) { return; }

    // Parent must not already be a descendant of child.
    for (entt::entity e = parent; e != entt::null;) {
        if (e == child) { return; }
        const auto* ancestor = registry.TryGet<Component::HierarchyComponent>(e);
        e = (ancestor && registry.Valid(ancestor->parent)) ? ancestor->parent : entt::null;
    }

    const Transform parentWorld = Component::ComputeWorldTransform(registry, parent);
    const Transform childWorld = Component::ComputeWorldTransform(registry, child);

    auto& node = registry.GetOrAdd<Component::HierarchyComponent>(child);
    node.parent = parent;
    node.parentStableId = registry.Get<Component::StableIdComponent>(parent).id;

    // Keep the child's world pose fixed.
    if (!registry.Has<Component::DynamicPhysicsBodyRuntime>(child)) {
        registry.GetMut<Component::TransformComponent>(child) = Component::ComposeLocalFromWorld(parentWorld, childWorld);
        registry.Set<Component::DirtyTransformRequest>(child);
    }

    state->bHierarchyOrderDirty = true;
}

void ClearParent(Engine::EngineState* state, entt::entity child, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    if (!registry.Valid(child) || !registry.Has<Component::HierarchyComponent>(child)) { return; }

    const Transform childWorld = Component::ComputeWorldTransform(registry, child);
    registry.Remove<Component::HierarchyComponent>(child);

    if (!registry.Has<Component::DynamicPhysicsBodyRuntime>(child)) {
        auto& local = registry.GetMut<Component::TransformComponent>(child);
        local.translation = childWorld.translation;
        local.rotation = childWorld.rotation;
        local.scale = childWorld.scale;
        registry.Set<Component::DirtyTransformRequest>(child);
    }

    state->bHierarchyOrderDirty = true;
}

void SetWorldTransform(Engine::EngineState* state, entt::entity entity, const Transform& world, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    if (!registry.Valid(entity) || !registry.Has<Component::TransformComponent>(entity)) { return; }

    const auto* node = registry.TryGet<Component::HierarchyComponent>(entity);
    if (node && registry.Valid(node->parent)) {
        // Cached parent world keeps both on the same one-frame-behind clock.
        const Transform parentWorld = registry.Get<Component::WorldTransformRuntime>(node->parent);
        registry.GetMut<Component::TransformComponent>(entity) = Component::ComposeLocalFromWorld(parentWorld, world);
    }
    else {
        registry.GetMut<Component::TransformComponent>(entity) = world;
    }
    registry.Set<Component::DirtyTransformRequest>(entity);
}

static Engine::ComponentEntry* FindPrefabComponentEntry(Engine::ComponentRegistry& componentRegistry, std::string_view opener)
{
    uint64_t typeId = 0;
    std::from_chars(opener.data(), opener.data() + opener.size(), typeId);
    const size_t* index = componentRegistry.registryMapping.Find(StringID{typeId});
    if (index == nullptr) {
        LOG_WARN(Engine, "Prefab component key {} matches no registered component; skipped", typeId);
        return nullptr;
    }
    Engine::ComponentEntry& entry = componentRegistry.registry[*index];
    return entry.bInstanceOnly ? nullptr : &entry;
}

static void ApplyPrefabBody(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Engine::WPrefabData& prefab, entt::entity entity, bool bOnlyMissing)
{
    prefab.Body().ForEachBlock([&](std::string_view opener, const Core::TextReader& compReader) {
        Engine::ComponentEntry* entry = FindPrefabComponentEntry(state->componentRegistry, opener);
        if (!entry || (bOnlyMissing && entry->has(ctx, state, registry, entity))) { return; }
        entry->deserialize(ctx, state, registry, entity, compReader);
    });
}

static uint32_t WritePrefabBody(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, Core::TextWriter& w)
{
    auto* transform = registry.TryGetMut<Component::TransformComponent>(entity);
    const glm::vec3 translation = transform ? transform->translation : glm::vec3(0.0f);
    if (transform) { transform->translation = glm::vec3(0.0f); }

    uint32_t componentCount = 0;
    for (Engine::ComponentEntry& entry : state->componentRegistry.registry) {
        if (entry.bInstanceOnly || !entry.has(ctx, state, registry, entity)) { continue; }
        w.BeginBlock(entry.typeId.id);
        entry.serialize(ctx, state, registry, entity, w);
        w.EndBlock();
        componentCount++;
    }

    if (transform) { transform->translation = translation; }
    return componentCount;
}

static bool WritePrefabFile(Engine::EngineContext* ctx, const Core::Path& path, uint64_t prefabId, std::string_view prefabName, const Core::Vector<std::byte>& body, uint32_t componentCount)
{
    uint64_t contentVersion = 1;
    if (Platform::FileExists(path)) {
        if (auto existing = Engine::ReadWPrefabHeader(path)) {
            contentVersion = existing->contentVersion + 1;
        }
    }

    Engine::WPrefabHeader header{};
    header.prefabId = prefabId;
    header.contentVersion = contentVersion;
    const auto nameLen = std::min(prefabName.size(), Engine::WPREFAB_NAME_LENGTH - 1);
    memcpy(header.name, prefabName.data(), nameLen);
    header.name[nameLen] = '\0';
    header.componentCount = componentCount;

    Core::Vector<std::byte> out(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    Engine::WriteWPrefabHeader(out, header);
    out.Append(body.Data(), body.Data() + body.Size());
    if (!Platform::WriteFile(path, out.Data(), out.Size())) {
        LOG_ERROR(Engine, "Failed to write prefab file '{}'", path.c_str());
        return false;
    }
    return true;
}

void SaveEntityAsPrefab(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, std::string_view prefabName)
{
    if (!ctx->bGameLoaded) {
        LOG_WARN(Engine, "Prefab save refused: game.dll is not loaded, game components would be lost");
        return;
    }
    if (registry.Has<Component::PrefabInstanceComponent>(entity) || entity == state->editor.editingPrefabEntity) {
        LOG_WARN(Engine, "Prefab save refused: the entity already belongs to a prefab, edit that prefab instead");
        return;
    }

    Core::InlineString s{prefabName};
    s.ToLower();
    s.Replace(' ', '_');
    s.Append(".wprefab");
    const Core::Path path = Platform::GetAssetPath() / "prefabs" / s.c_str();
    if (Platform::FileExists(path)) {
        LOG_WARN(Engine, "Prefab save refused: '{}' already exists", path.c_str());
        return;
    }

    Core::Vector<std::byte> body(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    Core::TextWriter w(body);
    const uint32_t componentCount = WritePrefabBody(ctx, state, registry, entity, w);
    const uint64_t prefabId = Random::NextU64();
    if (!WritePrefabFile(ctx, path, prefabId, prefabName, body, componentCount)) { return; }

    registry.Set<Component::PrefabInstanceComponent>(entity, StringID{prefabId});
    ctx->rescan.bResources = true;
    Engine::Toast(ctx, Engine::ToastLevel::Info, Core::InlineString<256>::Format("Saved prefab '%.*s' to '%s'", static_cast<int>(prefabName.size()), prefabName.data(), path.c_str()).c_str(), 3.0f);
}

entt::entity SpawnPrefab(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID prefabId, const glm::vec3& spawnPosition)
{
    const auto* meta = registry.Assets().GetPrefabMetadata(prefabId);
    if (!meta) {
        LOG_ERROR(Engine, "Prefab '{}' not found in registry", prefabId.ToString());
        return entt::null;
    }

    auto prefabData = Engine::ReadWPrefab(meta->source.c_str(), &ctx->memoryManager->AssetsScratch());
    if (!prefabData) {
        LOG_ERROR(Engine, "Failed to read prefab file '{}'", meta->source.c_str());
        return entt::null;
    }

    const entt::entity entity = CreateSceneEntity(state, registry);
    ApplyPrefabBody(ctx, state, registry, *prefabData, entity, false);
    registry.GetMut<Component::TransformComponent>(entity).translation = spawnPosition;
    registry.Set<Component::PrefabInstanceComponent>(entity, prefabId);

    LOG_TRACE(Engine, "Spawned prefab '{}' as entity {}", meta->prefabName.c_str(), entt::to_integral(entity));
    return entity;
}

void ResolvePrefabLoads(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;

    // Cache prefab bodies so each file is read once even with many instances
    Core::InlineMap<StringID, Engine::WPrefabData, 512> prefabCache;

    auto view = registry.View<Component::PrefabInstanceComponent>();
    for (auto entity : view) {
        auto& prefabInst = view.get<Component::PrefabInstanceComponent>(entity);

        const auto* meta = registry.Assets().GetPrefabMetadata(prefabInst.prefabId);
        if (!meta) {
            LOG_WARN(Engine, "Prefab '{}' not found for entity {}, skipping", prefabInst.prefabId.ToString(), entt::to_integral(entity));
            continue;
        }

        auto cacheIt = prefabCache.Find(prefabInst.prefabId);
        if (cacheIt == nullptr) {
            auto prefabData = Engine::ReadWPrefab(meta->source.c_str(), &ctx->memoryManager->AssetsScratch());
            if (!prefabData) {
                LOG_WARN(Engine, "Failed to read prefab file '{}'", meta->source.c_str());
                continue;
            }
            cacheIt = &prefabCache.Emplace(prefabInst.prefabId, std::move(*prefabData));
        }

        ApplyPrefabBody(ctx, state, registry, *cacheIt, entity, true);
    }
}

bool IsEditingPrefab(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (state->editor.editingPrefabEntity != entt::null && !registry.Valid(state->editor.editingPrefabEntity)) {
        state->editor.editingPrefabEntity = entt::null;
        state->editor.editingPrefabId = {};
    }
    return state->editor.editingPrefabEntity != entt::null;
}

entt::entity BeginPrefabEdit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID prefabId, const glm::vec3& position)
{
    if (!ctx->bGameLoaded || IsRunning(state) || IsEditingPrefab(state, registry)) {
        LOG_WARN(Engine, "Prefab edit refused: needs the game loaded, edit mode, and no other prefab edit open");
        return entt::null;
    }
    const auto* meta = registry.Assets().GetPrefabMetadata(prefabId);
    if (!meta) {
        LOG_ERROR(Engine, "Prefab '{}' not found in registry", prefabId.ToString());
        return entt::null;
    }
    auto prefabData = Engine::ReadWPrefab(meta->source.c_str(), &ctx->memoryManager->AssetsScratch());
    if (!prefabData) {
        LOG_ERROR(Engine, "Failed to read prefab file '{}'", meta->source.c_str());
        return entt::null;
    }

    const entt::entity entity = CreateSceneEntity(state, registry);
    registry.Add<Component::DoNotSerializeTag>(entity);
    ApplyPrefabBody(ctx, state, registry, *prefabData, entity, false);
    registry.GetMut<Component::TransformComponent>(entity).translation = position;

    state->editor.editingPrefabId = prefabId;
    state->editor.editingPrefabEntity = entity;
    LOG_INFO(Engine, "Editing prefab '{}'", meta->prefabName.c_str());
    return entity;
}

void StopPrefabEdit(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (!IsEditingPrefab(state, registry)) { return; }
    const entt::entity entity = state->editor.editingPrefabEntity;
    state->editor.selectedEntities.RemoveFirst(entity);
    registry.Destroy(entity);
    state->editor.editingPrefabEntity = entt::null;
    state->editor.editingPrefabId = {};
}

/** Pushes the old -> new prefab change into one instance; components it overrode, added or removed are left alone. */
static bool PropagatePrefabChange(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Core::TextReader& oldBody, const Core::TextReader& newBody, Core::Vector<std::byte>& fragment)
{
    bool bChanged = false;
    newBody.ForEachBlock([&](std::string_view opener, const Core::TextReader& after) {
        Engine::ComponentEntry* entry = FindPrefabComponentEntry(state->componentRegistry, opener);
        if (!entry) { return; }
        const Core::TextReader before = oldBody.Block(Core::ShortString(opener).c_str());
        if (entry->has(ctx, state, registry, entity)) {
            if (before.IsValid() && entry->propagate && entry->propagate(ctx, state, registry, entity, before, after)) {
                if (entry->typeId == TypeSID<Component::TransformComponent>()) {
                    registry.Set<Component::DirtyTransformRequest>(entity);
                }
                bChanged = true;
            }
        }
        else if (!before.IsValid()) {
            entry->deserialize(ctx, state, registry, entity, after);
            bChanged = true;
        }
    });
    oldBody.ForEachBlock([&](std::string_view opener, const Core::TextReader& before) {
        Engine::ComponentEntry* entry = FindPrefabComponentEntry(state->componentRegistry, opener);
        if (!entry || newBody.Block(Core::ShortString(opener).c_str()).IsValid() || !entry->has(ctx, state, registry, entity)) { return; }
        fragment.Clear();
        Core::TextWriter fw(fragment);
        entry->serialize(ctx, state, registry, entity, fw);
        if (std::string_view(reinterpret_cast<const char*>(fragment.Data()), fragment.Size()) == before.Span()) {
            entry->remove(ctx, state, registry, entity);
            bChanged = true;
        }
    });
    return bChanged;
}

uint32_t PropagatePrefabToInstances(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID prefabId, const Core::TextReader& oldBody, const Core::TextReader& newBody)
{
    Core::Vector<std::byte> fragment(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    uint32_t updated = 0;
    auto view = registry.View<Component::PrefabInstanceComponent>();
    for (auto entity : view) {
        if (view.get<Component::PrefabInstanceComponent>(entity).prefabId != prefabId) { continue; }
        if (!PropagatePrefabChange(ctx, state, registry, entity, oldBody, newBody, fragment)) { continue; }
        ++updated;
        ++state->editor.sceneEditGeneration;
        if (const auto* sc = registry.TryGet<Component::SceneRuntime>(entity); sc && !state->editor.modifiedScenes.Contains(sc->sceneId)) {
            state->editor.modifiedScenes.PushBack(sc->sceneId);
        }
    }
    return updated;
}

void ApplyPrefabEdit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (!IsEditingPrefab(state, registry)) { return; }
    const StringID prefabId = state->editor.editingPrefabId;
    const auto* meta = registry.Assets().GetPrefabMetadata(prefabId);
    if (!meta) {
        LOG_ERROR(Engine, "Prefab '{}' not found in registry", prefabId.ToString());
        return;
    }
    const Core::Path path = meta->source;
    const Core::InlineString<128> prefabName = meta->prefabName;

    auto oldData = Engine::ReadWPrefab(path.c_str(), &ctx->memoryManager->AssetsScratch());
    if (!oldData) {
        LOG_ERROR(Engine, "Failed to read prefab file '{}'", path.c_str());
        return;
    }

    Core::Vector<std::byte> body(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    Core::TextWriter w(body);
    const uint32_t componentCount = WritePrefabBody(ctx, state, registry, state->editor.editingPrefabEntity, w);
    Engine::BeginOpenAssetWrite(state, Engine::OpenAssetKind::Prefab, prefabId.id);
    const bool bWritten = WritePrefabFile(ctx, path, prefabId.id, prefabName.c_str(), body, componentCount);
    Engine::EndOpenAssetWrite(state, Engine::OpenAssetKind::Prefab, prefabId.id);
    if (!bWritten) { return; }

    const uint32_t updated = PropagatePrefabToInstances(ctx, state, registry, prefabId, oldData->Body(), Core::TextReader(body.Data(), body.Size()));

    Engine::Toast(ctx, Engine::ToastLevel::Info, Core::InlineString<256>::Format("Applied prefab '%s', %u loaded instances updated", prefabName.c_str(), updated).c_str(), 3.0f);
}

static void BeginPIESession(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, bool bUseRuntimeScenes)
{
    entt::entity stuck[16];
    const uint32_t stuckCount = FindStaticBodiesUnderMovers(state, stuck, registry);
    for (uint32_t i = 0; i < std::min(stuckCount, static_cast<uint32_t>(std::size(stuck))); ++i) {
        const auto* name = registry.TryGet<Component::NameComponent>(stuck[i]);
        LOG_WARN(Physics, "Static body '{}' is under a kinematic or dynamic body and will not follow it; make it kinematic", name ? name->name.c_str() : "Unnamed");
    }

#if WILL_EDITOR
    state->editor.pieSnapshot = SerializeAll(ctx, state, registry, state->editor.loadedScenes);
#endif

    LockStaticTransforms(ctx, state, registry);
    state->runStartTime = state->timeFrame->totalTime;
    state->bRunUsesRuntimeScenes = bUseRuntimeScenes;
    if (bUseRuntimeScenes) {
        ApplyRuntimeScenes(ctx, state, registry);
    }
}

static void RestorePIESnapshot(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
#if WILL_EDITOR
    Core::InlineVector<StringID, 8> scenesToUnload;
    for (Engine::RuntimeSceneMetadata scene : state->editor.loadedScenes) {
        scenesToUnload.PushBack(scene.sceneId);
    }
    UnloadScenes(ctx, state, registry, scenesToUnload);
    DeserializeAll(ctx, state, registry, state->editor.pieSnapshot);
    state->editor.pieSnapshot = {};
#endif
}

void PlayStart(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, bool bUseRuntimeScenes)
{
    ZoneScoped;
    if (!ctx->bGameLoaded) {
        LOG_WARN(Engine, "Play refused: game.dll is not loaded");
        return;
    }
    if (IsEditingPrefab(state, registry)) {
        LOG_WARN(Engine, "Play refused: stop editing the prefab first");
        return;
    }
    if (IsSimulating(state)) {
        SimulateStop(ctx, state, registry);
    }

    {
        auto camView = registry.View<Component::EditorCameraTag, Component::TransformComponent>();
        auto camEntity = camView.front();
        if (camEntity != entt::null) {
            const auto& transform = registry.Get<Component::TransformComponent>(camEntity);
            state->editor.pieCameraTranslation = transform.translation;
            state->editor.pieCameraRotation = transform.rotation;
        }
    }

    BeginPIESession(ctx, state, registry, bUseRuntimeScenes);

    state->runMode = Engine::RunMode::Play;
    state->inputContext = Engine::InputContext::Gameplay;
    ctx->setCursorHiddenFn(true);
    state->editor.selectedEntities.Clear();

    if (ctx->playStartFn) {
        ctx->   playStartFn(ctx, state);
    }
}

void PlayStop(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    if (ctx->playStopFn) {
        ctx->playStopFn(ctx, state);
    }

    RestorePIESnapshot(ctx, state, registry);

    state->runMode = Engine::RunMode::Edit;
    state->inputContext = Engine::InputContext::Editor;
    ctx->setCursorHiddenFn(false); {
        auto camView = registry.View<Component::EditorCameraTag, Component::CameraRuntime, Component::TransformComponent>();
        auto camEntity = camView.front();
        if (camEntity != entt::null) {
            auto& transform = registry.GetMut<Component::TransformComponent>(camEntity);
            transform.translation = state->editor.pieCameraTranslation;
            transform.rotation = state->editor.pieCameraRotation;
            state->requests.RequestRenderReset(Render::RenderReset::Cut);
        }
    }
}

void SimulateStart(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, bool bUseRuntimeScenes)
{
    ZoneScoped;
    if (!ctx->bGameLoaded) {
        LOG_WARN(Engine, "Simulate refused: game.dll is not loaded");
        return;
    }
    if (IsRunning(state)) { return; }
    if (IsEditingPrefab(state, registry)) {
        LOG_WARN(Engine, "Simulate refused: stop editing the prefab first");
        return;
    }

    BeginPIESession(ctx, state, registry, bUseRuntimeScenes);
    for (size_t i = state->editor.selectedEntities.Size(); i-- > 0;) {
        if (!registry.Valid(state->editor.selectedEntities[i])) {
            state->editor.selectedEntities.RemoveAt(i);
        }
    }
    state->runMode = Engine::RunMode::Simulate;
}

void SimulateStop(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    if (!IsSimulating(state)) { return; }

    Core::InlineVector<StringID, 64> selectedIds;
    for (entt::entity e : state->editor.selectedEntities) {
        if (const auto* stable = registry.TryGet<Component::StableIdComponent>(e); stable && !selectedIds.IsFull()) {
            selectedIds.PushBack(stable->id);
        }
    }

    RestorePIESnapshot(ctx, state, registry);
    state->runMode = Engine::RunMode::Edit;

    state->editor.selectedEntities.Clear();
    for (const StringID id : selectedIds) {
        if (const entt::entity e = FindEntity(state, id, registry); e != entt::null) {
            state->editor.selectedEntities.PushBack(e);
        }
    }
}
} // Engine
