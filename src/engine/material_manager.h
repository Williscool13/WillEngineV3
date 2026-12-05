//
// Created by William on 2025-12-30.
//

#ifndef WILL_ENGINE_MATERIAL_MANAGER_H
#define WILL_ENGINE_MATERIAL_MANAGER_H
#include <chrono>
#include <cstdint>

#include "assets/resources/material/material.h"
#include "assets/resources/text_material/text_material.h"
#include "core/math/random.h"
#include "core/string_id.h"
#include "core/containers/array.h"
#include "core/containers/fixed_map.h"
#include "core/containers/inline_vector.h"
#include "core/containers/span.h"
#include "core/memory/dirty_bits.h"
#include "core/memory/handle_allocator.h"
#include "core/memory/memory_manager.h"
#include "assets/ids/material_id.h"
#include "assets/ids/text_material_id.h"
#include "engine/catalog_table.h"
#include "engine/core/access_set.h"
#include "engine/material_store.h"
#include "render/render_config.h"
#include "render/interface/render_params.h"
#include "render/shaders/model_interop.h"
#include "render/shaders/text_interop.h"

namespace Engine
{
struct EngineContext;
class IAssetLoader;

/** Active material slots whose GPU payload changed, one set per host buffer slot. A service of its own so draining it does not conflict with MaterialManager readers. */
class MaterialUploadDirty
{
public:
    static constexpr const char* COMPONENT_NAME = "MaterialUploadDirty";

    void Init(Core::TlsfAllocator* alloc, Core::AllocTag tag);

    void Mark(uint32_t slot) { bits.Mark(slot); }

    void SetLightingMode(Render::LightingMode mode)
    {
        if (mode == uploadedLightingMode) { return; }
        uploadedLightingMode = mode;
        bits.MarkRange(0, Render::BINDLESS_MATERIAL_BUFFER_COUNT);
    }

    void SetMaterialView(Render::MaterialViewMode mode)
    {
        if (mode == uploadedMaterialView) { return; }
        uploadedMaterialView = mode;
        bits.MarkRange(0, Render::BINDLESS_MATERIAL_BUFFER_COUNT);
    }

    /** Fn: emit(offset, count) */
    template<typename Fn>
    void Drain(uint32_t setIndex, uint32_t limit, Fn&& emit) { bits.Drain(setIndex, limit, std::forward<Fn>(emit)); }

private:
    Core::DirtyBits bits;
    Render::LightingMode uploadedLightingMode{Render::LightingMode::Analytic};
    Render::MaterialViewMode uploadedMaterialView{Render::MaterialViewMode::Lit};
};

/** Active material slots whose payload changed since the last drain, independent of upload. */
class MaterialChangedDirty
{
public:
    static constexpr const char* COMPONENT_NAME = "MaterialChangedDirty";

    void Init(Core::TlsfAllocator* alloc, Core::AllocTag tag) { bits.Init(Render::BINDLESS_MATERIAL_BUFFER_COUNT, 1, alloc, tag); }

    void Mark(uint32_t slot) { bits.Mark(slot); }

    /** Fn: emit(offset, count) */
    template<typename Fn>
    void Drain(uint32_t limit, Fn&& emit) { bits.Drain(0, limit, std::forward<Fn>(emit)); }

private:
    Core::DirtyBits bits;
};

class MaterialManager final : public IMaterialStore
{
public:
    static constexpr const char* COMPONENT_NAME = "MaterialManager";
    using ACCESS_PARTS = Core::AccessParts<IMaterialStore, MaterialUploadDirty, MaterialChangedDirty>;

    /** Catalog record of a .wmaterial or .wtextmaterial; the definition itself lives in GetMaterials / GetTextMaterials. */
    struct CachedMaterialFile
    {
        Core::Path source;
        Core::InlineString<128> name;
        /** Hash of the file; the format has no content version. */
        uint64_t contentVersion{0};
    };

    MaterialManager(Core::MemoryManager& memoryManager, EngineContext* ctx, IAssetLoader* assetLoader);

    Assets::MaterialID CreateSynthesizedMaterial(const Assets::Material& mat);

    /**
     * Update a mutable material's contents. Textures and Samplers will resolve changes with the asset manager.
     * \n
     * @param id
     * @param material
     * @param bSerialize Should be false if called at runtime
     */
    void UpdateMutableMaterial(Assets::MaterialID id, const Assets::Material& material, bool bSerialize = false);

    void EditMutableMaterial(Assets::MaterialID id, const Assets::Material& material);
    bool SaveMutableMaterial(Assets::MaterialID id);
    bool RevertMutableMaterial(Assets::MaterialID id);
    [[nodiscard]] bool IsUnsaved(Assets::MaterialID id) const { return unsavedMaterials.Contains(id); }
    [[nodiscard]] Core::Span<const Assets::MaterialID> GetUnsavedMaterials() const { return {unsavedMaterials.Data(), unsavedMaterials.Size()}; }

    [[nodiscard]] Assets::MaterialID FindMutableMaterial(StringID name) const;

    void AcquireMaterial(Assets::MaterialID materialID);

    void ReleaseMaterial(Assets::MaterialID materialID);

    void ProcessRetirements();

    /**
     * @param name
     * @param subDirectory Folder under assets/materials to create the .wmaterial in. Empty means the materials root.
     */
    void CreateMaterial(std::string_view name, std::string_view subDirectory = {});

    /**
     * Moves the material's .wmaterial file on disk.
     * @param id
     * @param subDirectory Under assets/materials. Empty means the materials root.
     */
    bool MoveMutableMaterial(Assets::MaterialID id, std::string_view subDirectory);

    bool DeleteMutableMaterial(Assets::MaterialID id);

    bool RenameMutableMaterial(Assets::MaterialID id, std::string_view newName);

    void Scan();

    /** Retries texture resolve for runtime-loaded materials with unresolved slots; call after a rescan makes new textures loadable (e.g. freshly generated stubs). */
    void ResolveMissingTextures();

    /** Re-resolves every runtime-loaded material referencing the texture. */
    void RebindTexture(Assets::TextureID textureId);

    /** Publishes texture and sampler indices whose descriptors finished writing since the material was acquired. */
    void ResolvePendingTextures();

    // TextMaterial management
    void CreateTextMaterial(std::string_view name);
    void UpdateTextMaterial(Assets::TextMaterialID id, const Assets::TextMaterial& mat, bool bSerialize = true);
    bool DeleteTextMaterial(Assets::TextMaterialID id);

    bool RenameTextMaterial(Assets::TextMaterialID id, std::string_view newName);
    [[nodiscard]] Assets::TextMaterialID FindTextMaterial(StringID name) const;
    [[nodiscard]] const Assets::TextMaterial* GetTextMaterial(Assets::TextMaterialID id) const;
    [[nodiscard]] const Core::FixedMap<Assets::TextMaterialID, Assets::TextMaterial>& GetTextMaterials() const { return textMaterials; }

    [[nodiscard]] Assets::MaterialID GetDefaultMaterialID() const { return defaultMaterial; }
    [[nodiscard]] const MaterialProperties& GetDefaultMaterialProperties() const { return materials.At(defaultMaterial).props; }
    [[nodiscard]] const StringID& GetDefaultMaterialFragmentShader() const { return materials.At(defaultMaterial).fragmentShader; }
    [[nodiscard]] const StringID& GetDefaultMaterialLightingShader() const { return materials.At(defaultMaterial).lightingShader; }

    [[nodiscard]] Render::RenderMaterial GetDefaultRenderMaterial() const
    {
        Assets::Material mat = materials.At(defaultMaterial);
        return {mat.props, mat.fragmentShader, mat.lightingShader};
    }

    [[nodiscard]] bool DoesMutableMaterialExist(Assets::MaterialID materialID) const { return materials.Contains(materialID); }
    [[nodiscard]] const Core::FixedMap<Assets::MaterialID, uint32_t>& GetIdToEntryMap() const { return idToEntryMap; }


    [[nodiscard]] MaterialProperties GetProperties(Assets::MaterialID id) const;

    [[nodiscard]] Assets::MaterialTypeRegistry& GetMaterialTypes() { return materialTypes; }
    [[nodiscard]] const Assets::MaterialTypeRegistry& GetMaterialTypes() const { return materialTypes; }

    [[nodiscard]] const uint32_t GetActiveMaterialCount() const { return activeMaterialAllocator.GetCount(); }
    [[nodiscard]] const Core::FixedMap<Assets::MaterialID, Assets::Material>& GetMaterials() const { return materials; }

public: // IMaterialStore
    [[nodiscard]] const Core::Array<Assets::MaterialEntry, Render::BINDLESS_MATERIAL_BUFFER_COUNT>& GetActiveMaterials() const override { return activeMaterialBuffer; }

    [[nodiscard]] Render::RenderMaterial GetRenderMaterial(Assets::MaterialID id) const override;

    [[nodiscard]] const Assets::Material* GetMaterial(Assets::MaterialID id) const override;

    [[nodiscard]] TextRenderMaterial GetRenderTextMaterial(Assets::TextMaterialID id) const override;

public:
    uint32_t GetMaterialIndex(Assets::MaterialID id)
    {
        if (idToEntryMap.Contains(id)) {
            return idToEntryMap[id];
        }

        return UINT32_MAX;
    }

    [[nodiscard]] MaterialUploadDirty* GetUploadDirty() { return &uploadDirty; }
    [[nodiscard]] MaterialChangedDirty* GetChangedDirty() { return &changedDirty; }

private:
    void MarkDirty(Assets::MaterialID id);

    void MarkDirtyIndex(uint32_t index);

    /**
     * Publishes only slots whose descriptors are written.
     * @param mat
     * @return true while any slot is still loading
     */
    bool ResolveTextureSlots(Assets::Material& mat) const;

    void TrackPendingTextures(Assets::Material& mat);

    void ScanMaterialFile(const Core::Path& path, uint32_t generation);

    void ScanTextMaterialFile(const Core::Path& path, uint32_t generation);

private:
    EngineContext* ctx;
    Core::MemoryManager* memoryManager;
    IAssetLoader* assetLoader;

    Assets::MaterialID defaultMaterial{Assets::MaterialID::INVALID};
    Assets::MaterialTypeRegistry materialTypes;

    Core::Array<Assets::MaterialEntry, Render::BINDLESS_MATERIAL_BUFFER_COUNT> activeMaterialBuffer;
    Core::HandleAllocator<MaterialProperties, Render::BINDLESS_MATERIAL_BUFFER_COUNT> activeMaterialAllocator;

    Core::FixedMap<Assets::MaterialID, uint32_t> idToEntryMap;
    MaterialUploadDirty uploadDirty;
    MaterialChangedDirty changedDirty;

    /**
     * Contains:
     *  - Runtime generated materials from models. Immutable so we can alias by hashing.
     *  - User defined materials from .wmaterial files (see `materialCatalog`). Designed to be modifiable at runtime.
     */
    Core::FixedMap<Assets::MaterialID, Assets::Material> materials;
    CatalogTable<Assets::MaterialID, CachedMaterialFile> materialCatalog;
    Core::InlineVector<Assets::MaterialID, 64> unsavedMaterials;
    Core::InlineVector<Assets::MaterialID, Render::BINDLESS_MATERIAL_BUFFER_COUNT> pendingTextureMaterials;

    int32_t pendingMaterialLoadLogCount{0};
    std::chrono::steady_clock::time_point materialLoadLastActivity{};

    int32_t pendingMaterialRetireLogCount{0};
    std::chrono::steady_clock::time_point materialRetireLastActivity{};

    Core::FixedMap<Assets::TextMaterialID, Assets::TextMaterial> textMaterials;
    CatalogTable<Assets::TextMaterialID, CachedMaterialFile> textMaterialCatalog;
    uint32_t scanGeneration{0};
};
}

#endif //WILL_ENGINE_MATERIAL_MANAGER_H
