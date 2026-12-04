//
// Created by William on 2025-12-22.
//

#ifndef WILL_ENGINE_ASSET_MANAGER_H
#define WILL_ENGINE_ASSET_MANAGER_H

#include <atomic>

#include "asset_loader.h"
#include "asset_manager_config.h"
#include "asset_pool.h"
#include "engine/include/engine_context.h"
#include "core/containers/concurrent_slot_pool.h"
#include "core/memory/handle_allocator.h"
#include "core/memory/memory_manager.h"
#include "core/containers/array.h"
#include "core/containers/fixed_map.h"
#include "core/containers/inline_map.h"
#include "core/containers/vector.h"
#include "utils/logging/log.h"

namespace Assets
{
class AsyncAssetLoadManager;
}

namespace Render
{
struct ResourceManager;
}

namespace Engine
{
struct ResolveLoadResult
{
    int32_t modelLoadedCount{0};
    int32_t textureLoadedCount{0};
    int32_t cubeLoadedCount{0};
    int32_t textureArrayLoadedCount{0};
    int32_t samplerLoadedCount{0};
    int32_t fontLoadedCount{0};
    int32_t colliderLoadedCount{0};
};

struct ResolveUnloadResult
{
    int32_t modelUnloadedCount{0};
    int32_t fontUnloadedCount{0};
};

class AssetManager final : public IAssetLoader
{
public:
    static constexpr const char* COMPONENT_NAME = "AssetManager";
    static constexpr bool EXCLUSIVE_ONLY = true;

    AssetManager(Core::MemoryManager& memoryManager, Engine::EngineContext* ctx, Assets::AsyncAssetLoadManager* assetLoadManager, Render::ResourceManager* resourceManager);

    ~AssetManager();

    AssetManager(const AssetManager&) = delete;

    AssetManager& operator=(const AssetManager&) = delete;

    AssetManager(AssetManager&&) = delete;

    AssetManager& operator=(AssetManager&&) = delete;

public: // IAssetLoader
    [[nodiscard]] Assets::ModelID FindModelByName(std::string_view name) const override { return FindByName(modelCache, name); }
    [[nodiscard]] uint32_t GetActiveModelCount() const override { return models.Count(); }
    [[nodiscard]] uint32_t GetActiveTextureCount() const override { return textures.Count(); }
    [[nodiscard]] uint32_t GetActiveSamplerCount() const override { return samplers.Count(); }
    [[nodiscard]] uint32_t GetActiveCubemapCount() const override { return cubemaps.Count(); }
    [[nodiscard]] uint32_t GetActiveTextureArrayCount() const override { return textureArrays.Count(); }
    Assets::StaticModelHandle LoadModel(Assets::ModelID modelId) override;
    Assets::StaticModelHandle LoadProceduralModel(const Assets::ProceduralParams& params, const Assets::ProceduralRepeat& repeat = {}) override;
    Assets::StaticModelHandle LoadSplineModel(const Assets::SplineParams& params) override;
    Assets::StaticModelHandle LoadModuleModel(const Assets::ModuleParams& params) override;
    Assets::StaticModelHandle LoadText3DModel(Assets::FontID fontId, const Core::InlineString<256>& text, float depth, float flatness, float tracking, float scale, bool bSmoothNormals, Assets::Text3DAlign align, Assets::Text3DAnchor anchor, float wrapWidth, float bendRadius) override;
    Assets::StaticModel* GetModel(Assets::StaticModelHandle handle) override;
    const Assets::StaticModel* GetModel(Assets::StaticModelHandle handle) const override;
    void UnloadModel(Assets::StaticModelHandle handle) override;
    [[nodiscard]] bool IsModelFrozen(Assets::ModelID modelId) const override;
    [[nodiscard]] bool IsModelResident(Assets::ModelID modelId) const override { return models.Contains(modelId); }
    [[nodiscard]] const CatalogTable<Assets::ModelID, CachedModelMetadata>& GetModelCache() const override { return modelCache; }
    [[nodiscard]] const CachedModelMetadata* GetModelMetadata(Assets::ModelID modelID) const override { return modelCache.Find(modelID); }

    [[nodiscard]] Assets::SkinnedModelID FindSkinnedModelByName(std::string_view name) const override { return FindByName(skinnedModelCache, name); }
    [[nodiscard]] uint32_t GetActiveSkinnedModelCount() const override { return skinnedModels.Count(); }
    Assets::SkinnedModelHandle LoadSkinnedModel(Assets::SkinnedModelID modelId) override;
    Assets::SkinnedModel* GetSkinnedModel(Assets::SkinnedModelHandle handle) override { return skinnedModels.Get(handle); }
    const Assets::SkinnedModel* GetSkinnedModel(Assets::SkinnedModelHandle handle) const override { return skinnedModels.Get(handle); }
    void UnloadSkinnedModel(Assets::SkinnedModelHandle handle) override;
    [[nodiscard]] bool IsSkinnedModelResident(Assets::SkinnedModelID modelId) const override { return skinnedModels.Contains(modelId); }
    [[nodiscard]] const CatalogTable<Assets::SkinnedModelID, CachedSkinnedModelMetadata>& GetSkinnedModelCache() const override { return skinnedModelCache; }
    [[nodiscard]] const CachedSkinnedModelMetadata* GetSkinnedModelMetadata(Assets::SkinnedModelID modelId) const override { return skinnedModelCache.Find(modelId); }

    Assets::PhysicsColliderHandle LoadSplineCollider(const Assets::SplineParams& params, bool bHollow) override;
    Assets::PhysicsColliderHandle LoadProceduralCollider(const Assets::ProceduralParams& params, const Assets::ProceduralRepeat& repeat = {}) override;
    Assets::PhysicsColliderHandle LoadModelCollider(Assets::ModelID sourceModelId, Assets::PhysicsColliderKind kind, uint32_t nodeIndex = ~0u) override;
    Assets::PhysicsColliderHandle LoadText3DCollider(Assets::FontID fontId, const Core::InlineString<256>& text, float depth, float flatness, float tracking, float scale, bool bSmoothNormals, Assets::Text3DAlign align, Assets::Text3DAnchor anchor, float wrapWidth, float bendRadius, bool bPrecise) override;
    Assets::PhysicsColliderAsset* GetCollider(Assets::PhysicsColliderHandle handle) override;
    const Assets::PhysicsColliderAsset* GetCollider(Assets::PhysicsColliderHandle handle) const override;
    void UnloadCollider(Assets::PhysicsColliderHandle handle) override;
    [[nodiscard]] uint32_t GetActiveColliderCount() const override { return colliders.Count(); }

    [[nodiscard]] const CatalogTable<Assets::TextureID, CachedTextureMetadata>& GetTextureRegistry() const override { return textureRegistry; }
    [[nodiscard]] bool IsTextureLoaded(const Assets::TextureID textureId) const override { return textures.Contains(textureId); }
    [[nodiscard]] int32_t GetTextureBindlessIndex(const Assets::TextureID textureId) const override
    {
        const Assets::Texture* texture = textures.Get(textures.Find(textureId));
        if (texture == nullptr || texture->loadState != Assets::Texture::LoadState::Loaded) { return -1; }
        return static_cast<int32_t>(texture->bindlessHandle.index);
    }
    [[nodiscard]] bool IsTextureLoading(const Assets::TextureID textureId) const override
    {
        const Assets::Texture* texture = textures.Get(textures.Find(textureId));
        return texture != nullptr && texture->loadState == Assets::Texture::LoadState::Loading;
    }
    [[nodiscard]] Assets::TextureID FindTextureByName(std::string_view name) const override { return FindByName(textureRegistry, name); }
    Assets::Texture* LoadTexture(Assets::TextureID textureId) override;
    Assets::Texture* LoadProceduralTexture(StringID pipelineId, uint32_t width, uint32_t height, VkFormat format, bool mipmapped, Assets::Texture::Origin origin, Core::InlineString<128> displayName = {}) override;
    void UnloadTexture(Assets::TextureID id) override;
    [[nodiscard]] uint32_t GetTextureInfoCount() const override { return static_cast<uint32_t>(textureRegistry.Size() + textures.Count()); }

    Assets::Sampler* LoadSampler(Assets::SamplerDesc& samplerDesc) override;
    void UnloadSampler(Assets::SamplerDesc& desc) override;
    [[nodiscard]] int32_t GetSamplerBindlessIndex(const Assets::SamplerDesc& desc) const override;
    [[nodiscard]] bool IsSamplerLoading(const Assets::SamplerDesc& desc) const override;

    [[nodiscard]] Assets::EnvironmentMapID FindCubemapByName(std::string_view name) const override { return FindByName(cubemapCache, name); }
    [[nodiscard]] bool IsCubemapLoaded(const Assets::EnvironmentMapID cubemapId) const override { return cubemaps.Contains(cubemapId); }
    Assets::CubemapHandle LoadCubemap(Assets::EnvironmentMapID cubemapId) override;
    Assets::Cubemap* GetCubemap(Assets::CubemapHandle handle) override;
    const Assets::Cubemap* GetCubemap(Assets::CubemapHandle handle) const override;
    void UnloadCubemap(Assets::CubemapHandle handle) override;
    [[nodiscard]] const CatalogTable<Assets::EnvironmentMapID, CachedCubemapMetadata>& GetCubemapCache() const override { return cubemapCache; }
    [[nodiscard]] const CachedCubemapMetadata* GetCubemapMetadata(Assets::EnvironmentMapID cubemapId) const override { return cubemapCache.Find(cubemapId); }

    Assets::TextureArrayHandle LoadTextureArray(Assets::TextureArrayID textureArrayId) override;
    Assets::TextureArray* GetTextureArray(Assets::TextureArrayHandle handle) override;
    const Assets::TextureArray* GetTextureArray(Assets::TextureArrayHandle handle) const override;
    void UnloadTextureArray(Assets::TextureArrayHandle handle) override;
    [[nodiscard]] const CachedTextureArrayMetadata* GetTextureArrayMetadata(Assets::TextureArrayID textureArrayId) const override { return textureArrayCache.Find(textureArrayId); }

    [[nodiscard]] const ShadowMapInfo* GetShadowMapInfo(uint64_t shadowId) const override { return shadowMapRegistry.Find(Assets::TextureArrayID{shadowId}); }
    Assets::TextureArrayHandle LoadShadowMap(uint64_t shadowId) override;

    Assets::CubemapHandle LoadProbe(Assets::ProbeID probeId) override;
    void UnloadProbe(Assets::CubemapHandle handle) override;
    [[nodiscard]] const ProbeInfo* GetProbeInfo(Assets::ProbeID probeId) const override { return probeRegistry.Find(probeId); }

    [[nodiscard]] Assets::FontID FindFontByName(std::string_view name) const override { return FindByName(fontCache, name); }
    Assets::FontHandle LoadFont(Assets::FontID id) override;
    void UnloadFont(Assets::FontHandle handle) override;
    [[nodiscard]] bool IsFontFrozen(Assets::FontID fontId) const override;
    [[nodiscard]] bool IsFontResident(Assets::FontID fontId) const override { return fonts.Contains(fontId); }
    Assets::Font* GetFont(Assets::FontHandle handle) override;
    const Assets::Font* GetFont(Assets::FontHandle handle) const override;
    [[nodiscard]] const Assets::WGlyphInfo* GetGlyph(Assets::FontHandle handle, uint32_t codepoint) const override;
    [[nodiscard]] const CatalogTable<Assets::FontID, CachedFontMetadata>& GetFontCache() const override { return fontCache; }
    [[nodiscard]] const CachedFontMetadata* GetFontMetadata(Assets::FontID fontId) const override { return fontCache.Find(fontId); }
    [[nodiscard]] uint32_t GetActiveFontCount() const override { return fonts.Count(); }

    [[nodiscard]] const CatalogTable<StringID, CachedSceneMetadata>& GetSceneCache() const override { return sceneCache; }
    [[nodiscard]] const CachedSceneMetadata* GetSceneMetadata(StringID sceneId) const override;
    [[nodiscard]] Core::Span<const Core::Path> GetSceneFolders() const override { return sceneFolders; }
    [[nodiscard]] const CatalogTable<StringID, CachedPrefabMetadata>& GetPrefabCache() const override { return prefabCache; }
    [[nodiscard]] const CachedPrefabMetadata* GetPrefabMetadata(StringID prefabId) const override;
    [[nodiscard]] const CatalogTable<StringID, CachedPlayMetadata>& GetPlayCache() const override { return playCache; }

public: // Exclusive-only
    void FreezeModel(Assets::ModelID modelId);
    void UnfreezeModel(Assets::ModelID modelId);
    void FreezeFont(Assets::FontID fontId);
    void UnfreezeFont(Assets::FontID fontId);

    bool ReloadTexture(Assets::TextureID textureId);
    bool ReloadProceduralTexture(Assets::TextureID textureId);

    /** Hot-reload: refreshes an already-loaded cubemap's runtime fields from cubemapCache metadata and re-requests the async load. No-op if the cubemap is not currently resident. */
    bool ReloadCubemap(Assets::EnvironmentMapID cubemapId);

    /** Hot-reload: re-reads an already-loaded texture array from textureArrayCache. No-op if it is not resident. */
    bool ReloadTextureArray(Assets::TextureArrayID textureArrayId);

    /**
     * Populate a caller-owned ArenaFixedMap with info for every known texture (catalog + loaded runtime procedurals).
     * The map must be pre-allocated with sufficient capacity. Existing entries are overwritten on collision.
     * @param out Arena-backed map to fill; capacity must be >= total texture count.
     */
    void GetAllTextureInfos(Core::ArenaFixedMap<Assets::TextureID, EditorTextureInfo>& out) const;

    [[nodiscard]] bool HasPendingLoads() const;

    void LogPendingLoads() const;

    ResolveLoadResult ResolveLoads(Render::FrameBuffer& stagingFrameBuffer);

    void KickOffRetires();

    /** Reclaims drained assets. A reclaimed model or font may have lifted a hot-reload freeze. */
    ResolveUnloadResult ResolveUnloads();

    /**
     * Scan for assets. Done once in constructor, but editor calls this frequently to gather generated assets.
     * @param loadedScenes stay registered when their file is missing
     */
    void Scan(Core::Span<const StringID> loadedScenes = {});

    void RegisterProceduralTextures();

    /** IDs whose on-disk content_version changed on the most recent Scan(); cleared at the top of every Scan() call. */
    [[nodiscard]] Core::Span<const Assets::ModelID> GetChangedModelIds() const { return {changedModelIds.Data(), changedModelIds.Size()}; }
    [[nodiscard]] Core::Span<const Assets::TextureID> GetChangedTextureIds() const { return {changedTextureIds.Data(), changedTextureIds.Size()}; }
    [[nodiscard]] Core::Span<const Assets::FontID> GetChangedFontIds() const { return {changedFontIds.Data(), changedFontIds.Size()}; }
    [[nodiscard]] Core::Span<const Assets::EnvironmentMapID> GetChangedEnvironmentMapIds() const { return {changedEnvironmentMapIds.Data(), changedEnvironmentMapIds.Size()}; }
    [[nodiscard]] Core::Span<const Assets::TextureArrayID> GetChangedTextureArrayIds() const { return {changedTextureArrayIds.Data(), changedTextureArrayIds.Size()}; }

    void RegisterScene(StringID sceneId, const Core::Path& source);

    void UpdateSceneCachePath(StringID sceneId, const Core::Path& path, uint32_t entityCount);

    bool DeleteScene(StringID sceneId);

    /**
     * Renames or moves a scene's file (if it has one) and the runs beside it; the scene's name becomes the new stem.
     * @return false if the destination exists or the move fails
     */
    bool MoveScene(StringID sceneId, const Core::Path& newSource);

    bool DeletePrefab(StringID prefabId);

    std::atomic<bool> bVerboseLogging{false};

private:
    Core::MemoryManager* memoryManager{};
    Engine::EngineContext* ctx;
    Assets::AsyncAssetLoadManager* assetLoadManager;
    Render::ResourceManager* resourceManager;

    AssetPool<Assets::StaticModel, Assets::ModelID, MAX_LOADED_MODELS> models;
    AssetPool<Assets::SkinnedModel, Assets::SkinnedModelID, MAX_LOADED_SKINNED_MODELS> skinnedModels;

    Core::ConcurrentSlotPool<Assets::ModuleParams, MAX_LOADED_MODULE_MODELS> moduleParamsPool;
    Core::ConcurrentSlotPool<Assets::SplineParams, MAX_POOLED_SPLINE_PARAMS> splineParamsPool;
    Core::ConcurrentSlotPool<Assets::Text3DParams, MAX_POOLED_TEXT3D_PARAMS> text3DParamsPool;

    AssetPool<Assets::PhysicsColliderAsset, Assets::PhysicsColliderID, MAX_LOADED_COLLIDERS> colliders;
    AssetPool<Assets::Texture, Assets::TextureID, MAX_LOADED_TEXTURES> textures;
    AssetPool<Assets::Sampler, Assets::SamplerID, MAX_LOADED_SAMPLERS> samplers;
    AssetPool<Assets::Cubemap, Assets::EnvironmentMapID, MAX_LOADED_CUBEMAPS> cubemaps;
    AssetPool<Assets::TextureArray, Assets::TextureArrayID, MAX_LOADED_TEXTURE_ARRAYS> textureArrays;

    /** Batches per-tick counts into one "N <what>" line once activity has been idle ASSET_LOG_IDLE_SECONDS. */
    struct IdleLogCounter
    {
        int32_t pending{0};
        std::chrono::steady_clock::time_point lastActivity{};

        void Tick(int32_t thisTick, const char* what);
    };

    IdleLogCounter modelLoadLog{};
    IdleLogCounter textureLoadLog{};
    IdleLogCounter proceduralTextureLoadLog{};
    IdleLogCounter cubemapLoadLog{};
    IdleLogCounter samplerLoadLog{};

    AssetPool<Assets::Font, Assets::FontID, MAX_LOADED_FONTS> fonts;

    // Hot-reload freeze sets (editor-only): load resolve systems must not (re)acquire them until unfrozen.
    Core::InlineVector<Assets::ModelID, 16> frozenModelIds{};
    Core::InlineVector<Assets::FontID, 16> frozenFontIds{};

    IdleLogCounter fontLoadLog{};
    IdleLogCounter fontUnloadLog{};
    IdleLogCounter modelUnloadLog{};
    IdleLogCounter textureUnloadLog{};
    IdleLogCounter samplerUnloadLog{};

    std::atomic<int32_t> proceduralCounter{0};
    std::atomic<int32_t> splineCounter{0};
    std::atomic<int32_t> moduleCounter{0};
    std::atomic<int32_t> text3DCounter{0};
    std::atomic<int32_t> splineColliderCounter{0};
    std::atomic<int32_t> proceduralColliderCounter{0};
    std::atomic<int32_t> modelColliderCounter{0};
    std::atomic<int32_t> text3DColliderCounter{0};

private: // Asset Registry
    template<typename Id, typename Entry>
    static Id FindByName(const CatalogTable<Id, Entry>& table, std::string_view name)
    {
        const StringID sid{name.data(), name.size()};
        if (table.IsNameAmbiguous(sid)) {
            LOG_WARN(Asset, "FindByName('{}'): name is shared by several files; returning one of them", name);
        }
        return table.FindByName(sid);
    }

    Assets::Texture* LoadDiskTexture(Assets::TextureID textureId);

    CatalogTable<Assets::ModelID, CachedModelMetadata> modelCache;
    CatalogTable<Assets::SkinnedModelID, CachedSkinnedModelMetadata> skinnedModelCache;
    CatalogTable<Assets::FontID, CachedFontMetadata> fontCache;
    CatalogTable<Assets::TextureID, CachedTextureMetadata> textureRegistry;
    CatalogTable<Assets::EnvironmentMapID, CachedCubemapMetadata> cubemapCache;
    CatalogTable<Assets::ProbeID, ProbeInfo> probeRegistry;
    CatalogTable<Assets::TextureArrayID, CachedTextureArrayMetadata> textureArrayCache;
    CatalogTable<Assets::TextureArrayID, ShadowMapInfo> shadowMapRegistry;
    CatalogTable<StringID, CachedSceneMetadata> sceneCache;
    CatalogTable<StringID, CachedPrefabMetadata> prefabCache;
    CatalogTable<StringID, CachedPlayMetadata> playCache;
    uint32_t scanGeneration{0};
    Core::InlineVector<Core::Path, 64> sceneFolders{};

    Core::Vector<Assets::ModelID> changedModelIds;
    Core::Vector<Assets::TextureID> changedTextureIds;
    Core::Vector<Assets::FontID> changedFontIds;
    Core::Vector<Assets::EnvironmentMapID> changedEnvironmentMapIds;
    Core::Vector<Assets::TextureArrayID> changedTextureArrayIds;

    struct DeferredTextureBindingRelease
    {
        Render::BindlessTextureHandle handle{};
        uint64_t releaseFrame{0};
        Render::AllocatedImage image{};
        Render::ImageView imageView{};
    };

    struct DeferredCubemapBindingRelease
    {
        Render::BindlessCubemapHandle handle{};
        uint64_t releaseFrame{0};
    };

    struct DeferredTextureArrayRelease
    {
        Render::BindlessTextureArrayHandle handle{};
        uint64_t releaseFrame{0};
        Render::AllocatedImage image{};
        Render::ImageView imageView{};
    };

    /** Old bindless slots orphaned by Reload*; released in ResolveUnloads once in-flight frames can no longer reference them. */
    Core::Vector<DeferredTextureBindingRelease> deferredTextureBindingReleases;
    Core::Vector<DeferredCubemapBindingRelease> deferredCubemapBindingReleases;
    Core::Vector<DeferredTextureArrayRelease> deferredTextureArrayReleases;
};
} // Engine

#endif //WILL_ENGINE_ASSET_MANAGER_H
