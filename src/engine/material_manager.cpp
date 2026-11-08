//
// Created by William on 2025-12-30.
//

#include "material_manager.h"

#include "assets/resources/text_material/text_material.h"
#include "resources/text_material/text_material_format.h"

#include <chrono>

#include "asset_manager_config.h"

#include "core/containers/vector.h"
#include "core/hash/xxh3.h"
#include "core/serialization/text_parse.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "resources/material/material_format.h"
#include "engine/include/engine_context.h"
#include "render/interface/render_interface.h"
#include "utils/logging/log.h"
#include "engine/asset_manager.h"
#include "platform/file_utils.h"
#include "platform/paths.h"


namespace Engine
{
static bool SaveMaterialFile(Core::TlsfAllocator* scratch, const Core::Path& path, const WMaterialHeader& header, const Assets::Material& mat)
{
    Core::Vector<std::byte> out(scratch, Core::AllocTag::AssetManager);
    WriteWMaterialHeader(out, header);
    Core::TextWriter w(out);
    Assets::SerializeMaterial(mat, w);
    return Platform::WriteFile(path, out.Data(), out.Size());
}

static bool SaveTextMaterialFile(Core::TlsfAllocator* scratch, const Core::Path& path, const WTextMaterialHeader& header, const Assets::TextMaterial& mat)
{
    Core::Vector<std::byte> out(scratch, Core::AllocTag::AssetManager);
    WriteWTextMaterialHeader(out, header);
    Core::TextWriter w(out);
    Assets::SerializeTextMaterial(mat, w);
    return Platform::WriteFile(path, out.Data(), out.Size());
}

void MaterialUploadDirty::Init(Core::TlsfAllocator* alloc, Core::AllocTag tag)
{
    bits.Init(Render::BINDLESS_MATERIAL_BUFFER_COUNT, Render::FRAME_BUFFER_COUNT, alloc, tag);
}

MaterialManager::MaterialManager(Core::MemoryManager& memoryManager, Engine::EngineContext* ctx, IAssetLoader* assetLoader)
    : ctx(ctx),
      memoryManager(&memoryManager),
      assetLoader(assetLoader),
      idToEntryMap(&memoryManager.Persistent(), Core::AllocTag::AssetManager, 2 * MAX_LOADED_MATERIALS),
      materials(&memoryManager.Persistent(), Core::AllocTag::AssetManager, MAX_LOADED_MATERIALS),
      textMaterials(&memoryManager.Persistent(), Core::AllocTag::AssetManager, MAX_LOADED_TEXT_MATERIALS)
{
    materialCatalog.Init(&memoryManager.Virtual(), &memoryManager.Persistent(), Core::AllocTag::AssetManager, MAX_LOADED_MATERIALS, "Material");
    textMaterialCatalog.Init(&memoryManager.Virtual(), &memoryManager.Persistent(), Core::AllocTag::AssetManager, MAX_LOADED_TEXT_MATERIALS, "Text material");
    uploadDirty.Init(&memoryManager.Persistent(), Core::AllocTag::AssetManager);
    changedDirty.Init(&memoryManager.Persistent(), Core::AllocTag::AssetManager);

    Assets::Material defaultMat{};
    defaultMat.props = {
        .colorFactor = {1.0f, 1.0f, 1.0f, 1.0f}, // white
        .metalRoughFactors = {0.0f, 1.0f, 0.0f, 0.0f}, // non-metallic, rough
        .textureImageIndices = {-1, -1, -1, -1},
        .textureSamplerIndices = {-1, -1, -1, -1},
        .textureImageIndices2 = {-1, -1, -1, -1},
        .textureSamplerIndices2 = {-1, -1, -1, -1},
        .colorUvTransform = {1.0f, 1.0f, 0.0f, 0.0f}, // identity
        .metalRoughUvTransform = {1.0f, 1.0f, 0.0f, 0.0f},
        .normalUvTransform = {1.0f, 1.0f, 0.0f, 0.0f},
        .emissiveUvTransform = {1.0f, 1.0f, 0.0f, 0.0f},
        .occlusionUvTransform = {1.0f, 1.0f, 0.0f, 0.0f},
        .emissiveFactor = {0.0f, 0.0f, 0.0f, 0.0f}, // no emission
        .alphaProperties = {0.5f, 0.0f, 0.0f, 0.0f}, // alpha cutoff, opaque, single-sided, lit
        .physicalProperties = {1.5f, 0.0f, 1.0f, 1.0f} // IOR 1.5, no dispersion, normal scale 1.0, full occlusion
    };

    // No texture refs -- factors alone define the default material appearance.
    defaultMat.samplerDesc[0] = Assets::SamplerDesc{};
    defaultMat.samplerDesc[1] = Assets::SamplerDesc{};
    defaultMat.samplerDesc[2] = Assets::SamplerDesc{};
    defaultMat.samplerDesc[3] = Assets::SamplerDesc{};
    defaultMat.samplerDesc[4] = Assets::SamplerDesc{};
    defaultMat.samplerDesc[5] = Assets::SamplerDesc{};
    defaultMaterial = CreateSynthesizedMaterial(defaultMat);

    // Default material is always resident
    AcquireMaterial(defaultMaterial);

    ctx->rescan.bMaterials.store(true, std::memory_order_release);
    Scan();
}

Assets::MaterialID MaterialManager::CreateSynthesizedMaterial(const Assets::Material& mat)
{
    Assets::MaterialID matId = Assets::HashMaterial(mat);
    if (materials.Contains(matId)) {
        return matId;
    }

    Assets::Material m = mat;
    m.name = Core::InlineString<128>("__synthesized__");
    m.id = matId;
    m.bSynthesized = true;
    m.bIsRuntimeLoaded = false;

    materials[matId] = m;
    pendingMaterialLoadLogCount++;
    materialLoadLastActivity = std::chrono::steady_clock::now();

    return matId;
}


void MaterialManager::AcquireMaterial(Assets::MaterialID materialID)
{
    Assets::MaterialEntry* entry{nullptr};
    if (idToEntryMap.Contains(materialID)) {
        entry = &activeMaterialBuffer[idToEntryMap[materialID]];
    }
    else {
        auto handle = activeMaterialAllocator.Add();
        idToEntryMap[materialID] = handle.index;

        entry = &activeMaterialBuffer[idToEntryMap[materialID]];
        entry->id = materialID;
        entry->handle = handle;
    }

    bool bChanged = entry->refCounter == 0;
    entry->refCounter++;

    auto it = materials.Find(materialID);
    assert(it && "Material acquired but does not exist in the materials map");

    Assets::Material& mat = *it;

    // todo material needs to be marked as "in progress". And the model should only be loaded if the material is ready, which should only be true if all the textures and samplers are ready.
    if (!mat.bIsRuntimeLoaded) {
        auto resolveTexture = [&](Assets::TextureID id) -> int32_t {
            if (!id.IsValid()) return -1;
            Assets::Texture* tex = assetLoader->LoadTexture(id);
            return tex ? static_cast<int32_t>(tex->bindlessHandle.index) : -1;
        };

        auto resolveSampler = [&](Assets::SamplerDesc& desc) -> int32_t {
            Assets::Sampler* s = assetLoader->LoadSampler(desc);
            return s ? static_cast<int32_t>(s->bindlessHandle.index) : ASSET_SAMPLER_LINEAR_BINDLESS_INDEX;
        };

        mat.props.textureImageIndices.x = resolveTexture(mat.textureRefs[0]);
        mat.props.textureImageIndices.y = resolveTexture(mat.textureRefs[1]);
        mat.props.textureImageIndices.z = resolveTexture(mat.textureRefs[2]);
        mat.props.textureImageIndices.w = resolveTexture(mat.textureRefs[3]);
        mat.props.textureImageIndices2.x = resolveTexture(mat.textureRefs[4]);
        mat.props.textureImageIndices2.y = resolveTexture(mat.textureRefs[5]);

        mat.props.textureSamplerIndices.x = resolveSampler(mat.samplerDesc[0]);
        mat.props.textureSamplerIndices.y = resolveSampler(mat.samplerDesc[1]);
        mat.props.textureSamplerIndices.z = resolveSampler(mat.samplerDesc[2]);
        mat.props.textureSamplerIndices.w = resolveSampler(mat.samplerDesc[3]);
        mat.props.textureSamplerIndices2.x = resolveSampler(mat.samplerDesc[4]);
        mat.props.textureSamplerIndices2.y = resolveSampler(mat.samplerDesc[5]);

        mat.bIsRuntimeLoaded = true;
        pendingMaterialLoadLogCount++;
        materialLoadLastActivity = std::chrono::steady_clock::now();
        bChanged = true;
    }

    if (bChanged) { MarkDirtyIndex(entry->handle.index); }
}

void MaterialManager::ReleaseMaterial(Assets::MaterialID materialID)
{
    // Default material is always resident
    if (materialID == defaultMaterial) { return; }

    Assets::MaterialEntry* entry{nullptr};
    if (idToEntryMap.Contains(materialID)) {
        entry = &activeMaterialBuffer[idToEntryMap[materialID]];
    }

    if (!entry) {
        LOG_WARN(Engine, "Material was released but doesn't exist in the active material buffer");
        return;
    }

    entry->refCounter--;

    if (entry->refCounter == 0) {
        entry->retireFrame = ctx->currentRenderFrame + Render::FRAME_BUFFER_COUNT + 1;
    }
}

void MaterialManager::ProcessRetirements()
{
    for (Assets::MaterialEntry& entry : activeMaterialBuffer) {
        if (!entry.handle.IsValid()) {
            continue;
        }

        if (entry.refCounter == 0) {
            if (ctx->currentRenderFrame >= entry.retireFrame) {
                auto it = materials.Find(entry.id);
                assert(it && "Material released but does not exist in the materials map");

                Assets::Material& mat = *it;
                for (Assets::TextureID texID : mat.textureRefs) {
                    if (texID.IsValid()) {
                        assetLoader->UnloadTexture(texID);
                    }
                }
                for (Assets::SamplerDesc desc : mat.samplerDesc) {
                    assetLoader->UnloadSampler(desc);
                }

                assert(mat.bIsRuntimeLoaded && "Material released but it was never runtime loaded to begin with");
                mat.bIsRuntimeLoaded = false;

                MarkDirtyIndex(entry.handle.index);
                activeMaterialAllocator.Remove(entry.handle);
                idToEntryMap.Remove(entry.id);
                entry = {};

                pendingMaterialRetireLogCount++;
                materialRetireLastActivity = std::chrono::steady_clock::now();
            }
        }
    }

    if (pendingMaterialLoadLogCount > 0 && (std::chrono::steady_clock::now() - materialLoadLastActivity) >= std::chrono::seconds(ASSET_LOG_IDLE_SECONDS)) {
        LOG_INFO(Engine, "{} material(s) loaded", pendingMaterialLoadLogCount);
        pendingMaterialLoadLogCount = 0;
    }

    if (pendingMaterialRetireLogCount > 0 && (std::chrono::steady_clock::now() - materialRetireLastActivity) >= std::chrono::seconds(ASSET_LOG_IDLE_SECONDS)) {
        LOG_INFO(Engine, "{} material(s) retired", pendingMaterialRetireLogCount);
        pendingMaterialRetireLogCount = 0;
    }
}


void MaterialManager::UpdateMutableMaterial(Assets::MaterialID id, const Assets::Material& newMat, bool bSerialize)
{
    // todo: snapshot and restore for PIE materials

    auto it = materials.Find(id);
    if (!it) { return; }
    if (it->immutable && newMat.immutable) { return; }

    Assets::Material& mat = *it;

    auto serialize = [&]() {
        WMaterialHeader header{};
        header.materialId = mat.id.id;
        const auto nameLen = std::min(mat.name.Size(), WMATERIAL_NAME_LENGTH - 1);
        memcpy(header.name, mat.name.c_str(), nameLen);
        header.name[nameLen] = '\0';

        SaveMaterialFile(&memoryManager->AssetsScratch(), mat.sourcePath, header, mat);
    };

    // Save old resolved indices before overwriting props (caller doesn't know bindless indices)
    const glm::ivec4 oldTexIdx = mat.props.textureImageIndices;
    const glm::ivec4 oldTexIdx2 = mat.props.textureImageIndices2;
    const glm::ivec4 oldSamplerIdx = mat.props.textureSamplerIndices;
    const glm::ivec4 oldSamplerIdx2 = mat.props.textureSamplerIndices2;

    mat.props = newMat.props;
    mat.fragmentShader = newMat.fragmentShader;
    mat.lightingShader = newMat.lightingShader;

    if (!mat.bIsRuntimeLoaded) {
        for (int32_t i = 0; i < 6; ++i) {
            mat.textureRefs[i] = newMat.textureRefs[i];
            mat.samplerDesc[i] = newMat.samplerDesc[i];
        }
        if (bSerialize) { serialize(); }
        return;
    }

    // Restore old resolved indices as baseline; changed slots will be overwritten below
    mat.props.textureImageIndices = oldTexIdx;
    mat.props.textureImageIndices2 = oldTexIdx2;
    mat.props.textureSamplerIndices = oldSamplerIdx;
    mat.props.textureSamplerIndices2 = oldSamplerIdx2;

    auto texIdxRef = [&](int32_t slot) -> int32_t& {
        switch (slot) {
            case 0: return mat.props.textureImageIndices.x;
            case 1: return mat.props.textureImageIndices.y;
            case 2: return mat.props.textureImageIndices.z;
            case 3: return mat.props.textureImageIndices.w;
            case 4: return mat.props.textureImageIndices2.x;
            default: return mat.props.textureImageIndices2.y;
        }
    };
    auto samplerIdxRef = [&](int32_t slot) -> int32_t& {
        switch (slot) {
            case 0: return mat.props.textureSamplerIndices.x;
            case 1: return mat.props.textureSamplerIndices.y;
            case 2: return mat.props.textureSamplerIndices.z;
            case 3: return mat.props.textureSamplerIndices.w;
            case 4: return mat.props.textureSamplerIndices2.x;
            default: return mat.props.textureSamplerIndices2.y;
        }
    };

    for (int32_t i = 0; i < 6; ++i) {
        if (mat.textureRefs[i] != newMat.textureRefs[i]) {
            if (mat.textureRefs[i].IsValid()) {
                assetLoader->UnloadTexture(mat.textureRefs[i]);
            }
            mat.textureRefs[i] = newMat.textureRefs[i];
            Assets::Texture* tex = newMat.textureRefs[i].IsValid() ? assetLoader->LoadTexture(newMat.textureRefs[i]) : nullptr;
            texIdxRef(i) = tex ? static_cast<int32_t>(tex->bindlessHandle.index) : -1;
        }

        if (mat.samplerDesc[i] != newMat.samplerDesc[i]) {
            assetLoader->UnloadSampler(mat.samplerDesc[i]);
            mat.samplerDesc[i] = newMat.samplerDesc[i];
            Assets::Sampler* s = assetLoader->LoadSampler(mat.samplerDesc[i]);
            samplerIdxRef(i) = s ? static_cast<int32_t>(s->bindlessHandle.index) : ASSET_SAMPLER_LINEAR_BINDLESS_INDEX;
        }
    }

    MarkDirty(id);
    if (bSerialize) { serialize(); }
}

void MaterialManager::EditMutableMaterial(Assets::MaterialID id, const Assets::Material& material)
{
    if (!unsavedMaterials.Contains(id) && unsavedMaterials.IsFull()) {
        UpdateMutableMaterial(id, material, true);
        return;
    }
    UpdateMutableMaterial(id, material, false);
    if (!unsavedMaterials.Contains(id)) { unsavedMaterials.PushBack(id); }
}

bool MaterialManager::SaveMutableMaterial(Assets::MaterialID id)
{
    const Assets::Material* mat = materials.Find(id);
    if (!mat || mat->bSynthesized || mat->sourcePath.IsEmpty()) { return false; }

    WMaterialHeader header{};
    header.materialId = mat->id.id;
    const auto nameLen = std::min(mat->name.Size(), WMATERIAL_NAME_LENGTH - 1);
    memcpy(header.name, mat->name.c_str(), nameLen);
    header.name[nameLen] = '\0';
    if (!SaveMaterialFile(&memoryManager->AssetsScratch(), mat->sourcePath, header, *mat)) {
        Toast(ctx, ToastLevel::Error, Core::InlineString<256>::Format("Saving material '%s' failed", mat->name.c_str()).c_str(), 0.0f);
        return false;
    }
    if (CachedMaterialFile* file = materialCatalog.Find(id)) {
        const Platform::ScopedFileMapping written(mat->sourcePath);
        if (written.data) { file->contentVersion = Hash(written.data, written.size); }
    }
    unsavedMaterials.RemoveFirst(id);
    return true;
}

bool MaterialManager::RevertMutableMaterial(Assets::MaterialID id)
{
    const Assets::Material* current = materials.Find(id);
    if (!current || current->sourcePath.IsEmpty()) { return false; }
    const Core::Path path = current->sourcePath;

    Platform::ScopedFileMapping map(path);
    const auto header = map.data ? ReadWMaterialHeader(map.data, map.size) : std::nullopt;
    if (!header) { return false; }
    const Core::TextReader r(map.data + header->dataOffset, map.size - header->dataOffset);
    Assets::Material mat = Assets::DeserializeMaterial(r, path);
    mat.id = id;
    unsavedMaterials.RemoveFirst(id);
    UpdateMutableMaterial(id, mat, false);
    return true;
}

void MaterialManager::ResolveMissingTextures()
{
    int32_t resolvedCount = 0;
    for (auto pair : materials) {
        Assets::Material& mat = pair.value;
        if (!mat.bIsRuntimeLoaded) { continue; }

        auto texIdxRef = [&](int32_t slot) -> int32_t& {
            switch (slot) {
                case 0: return mat.props.textureImageIndices.x;
                case 1: return mat.props.textureImageIndices.y;
                case 2: return mat.props.textureImageIndices.z;
                case 3: return mat.props.textureImageIndices.w;
                case 4: return mat.props.textureImageIndices2.x;
                default: return mat.props.textureImageIndices2.y;
            }
        };

        for (int32_t i = 0; i < 6; ++i) {
            if (!mat.textureRefs[i].IsValid() || texIdxRef(i) != -1) { continue; }
            Assets::Texture* tex = assetLoader->LoadTexture(mat.textureRefs[i]);
            if (tex) {
                texIdxRef(i) = static_cast<int32_t>(tex->bindlessHandle.index);
                resolvedCount++;
                MarkDirty(mat.id);
            }
        }
    }
    if (resolvedCount > 0) {
        LOG_INFO(Engine, "Resolved {} previously missing material texture slot(s)", resolvedCount);
    }
}

void MaterialManager::RebindTexture(Assets::TextureID textureId, int32_t bindlessIndex)
{
    for (auto pair : materials) {
        Assets::Material& mat = pair.value;
        for (int32_t i = 0; i < 6; ++i) {
            if (mat.textureRefs[i] != textureId) { continue; }
            if (i < 4) {
                mat.props.textureImageIndices[i] = bindlessIndex;
            }
            else {
                mat.props.textureImageIndices2[i - 4] = bindlessIndex;
            }
            MarkDirty(mat.id);
        }
    }
}

void MaterialManager::MarkDirty(Assets::MaterialID id)
{
    const uint32_t* index = idToEntryMap.Find(id);
    if (index) { MarkDirtyIndex(*index); }
}

void MaterialManager::MarkDirtyIndex(uint32_t index)
{
    uploadDirty.Mark(index);
    changedDirty.Mark(index);
}

Assets::MaterialID MaterialManager::FindMutableMaterial(StringID name) const
{
    return materialCatalog.FindByName(name);
}

const Assets::Material* MaterialManager::GetMaterial(Assets::MaterialID id) const
{
    return materials.Find(id);
}

MaterialProperties MaterialManager::GetProperties(Assets::MaterialID id) const
{
    const Assets::Material* mat = materials.Find(id);
    if (mat == nullptr) {
        return MaterialProperties();
    }

    return mat->props;
}

Render::RenderMaterial MaterialManager::GetRenderMaterial(Assets::MaterialID id) const
{
    const Assets::Material* mat = materials.Find(id);
    if (mat == nullptr) {
        return GetDefaultRenderMaterial();
    }

    return {mat->props, mat->fragmentShader, mat->lightingShader};
}

bool MaterialManager::MoveMutableMaterial(Assets::MaterialID id, std::string_view subDirectory)
{
    Assets::Material* mat = materials.Find(id);
    if (!mat || mat->bSynthesized || mat->sourcePath.IsEmpty()) { return false; }

    Core::Path newDir = Platform::GetAssetPath() / "materials";
    if (!subDirectory.empty()) {
        newDir = newDir / subDirectory;
    }
    if (newDir == mat->sourcePath.Parent()) { return false; }

    const Core::Path newPath = newDir / mat->sourcePath.Filename();
    if (Platform::FileExists(newPath)) { return false; }

    Platform::CreateDirectories(newDir.c_str());
    if (!Platform::RenameFile(mat->sourcePath, newPath)) { return false; }
    mat->sourcePath = newPath;
    if (CachedMaterialFile* file = materialCatalog.Find(id)) { file->source = newPath; }
    return true;
}

bool MaterialManager::DeleteMutableMaterial(Assets::MaterialID id)
{
    auto it = materials.Find(id);
    if (it == nullptr) { return false; }
    if (it->bSynthesized) { return false; }

    if (Platform::FileExists(it->sourcePath) && !Platform::MoveToRecycleBin(it->sourcePath)) {
        LOG_ERROR(Asset, "Failed to delete material '{}'", it->sourcePath.c_str());
        return false;
    }

    materialCatalog.Remove(id);
    materialCatalog.RebuildNames();
    materials.Remove(id);
    unsavedMaterials.RemoveFirst(id);
    return true;
}

bool MaterialManager::RenameMutableMaterial(Assets::MaterialID id, std::string_view newName)
{
    Assets::Material* mat = materials.Find(id);
    if (!mat || mat->bSynthesized) { return false; }

    const StringID newSid(newName.data(), newName.size());
    if (materialCatalog.FindByName(newSid).IsValid()) { return false; }

    mat->name = Core::InlineString<128>(newName);

    if (!mat->sourcePath.IsEmpty()) {
        Core::InlineString<256> newFileName(newName);
        newFileName.Append(".wmaterial");
        Core::Path newPath = mat->sourcePath.Parent() / newFileName.c_str();

        Platform::RenameFile(mat->sourcePath, newPath);
        mat->sourcePath = newPath;

        WMaterialHeader header{};
        header.materialId = mat->id.id;
        const auto nameLen = std::min(newName.size(), WMATERIAL_NAME_LENGTH - 1);
        memcpy(header.name, newName.data(), nameLen);
        header.name[nameLen] = '\0';

        if (SaveMaterialFile(&memoryManager->AssetsScratch(), newPath, header, *mat)) { unsavedMaterials.RemoveFirst(id); }
    }

    if (CachedMaterialFile* file = materialCatalog.Find(id)) {
        file->name = mat->name;
        file->source = mat->sourcePath;
    }
    materialCatalog.SetName(id, newSid);
    materialCatalog.RebuildNames();
    return true;
}

void MaterialManager::CreateMaterial(std::string_view name, std::string_view subDirectory)
{
    Core::Path matDir = Platform::GetAssetPath() / "materials";
    if (!subDirectory.empty()) {
        matDir = matDir / subDirectory;
    }
    Platform::CreateDirectories(matDir.c_str());
    auto fileName = Core::InlineString(name);
    fileName.Append(".wmaterial");
    const Core::Path matPath = matDir / fileName.c_str();

    Assets::Material mat{};
    mat.name = Core::InlineString<128>(name);
    mat.id = Assets::MaterialID{Random::NextU64()};
    mat.props = GetDefaultMaterialProperties();
    mat.fragmentShader = GetDefaultMaterialFragmentShader();
    mat.lightingShader = GetDefaultMaterialLightingShader();
    mat.props.colorFactor = {Random::Float(), Random::Float(), Random::Float(), 1.0f}; // todo
    mat.sourcePath = matPath;

    WMaterialHeader header{};
    header.materialId = mat.id.id;
    const auto nameLen = std::min(name.size(), WMATERIAL_NAME_LENGTH - 1);
    memcpy(header.name, name.data(), nameLen);
    header.name[nameLen] = '\0';

    SaveMaterialFile(&memoryManager->AssetsScratch(), matPath, header, mat);

    ctx->rescan.bMaterials.store(true, std::memory_order_release);
}

void MaterialManager::Scan()
{
    bool expectedRescan = true;
    if (!ctx->rescan.bMaterials.compare_exchange_strong(expectedRescan, false, std::memory_order::acq_rel, std::memory_order::relaxed)) { return; }

    const uint32_t generation = ++scanGeneration;
    Core::Vector<Core::Path> paths(&memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    Platform::RecursiveDirectoryIterator(Platform::GetAssetPath(), paths);
    for (const Core::Path& path : paths) {
        const auto ext = path.Extension();
        if (ext == ".wmaterial") { ScanMaterialFile(path, generation); }
        else if (ext == ".wtextmaterial") { ScanTextMaterialFile(path, generation); }
    }

    // In-use materials keep their entry and definition until they retire.
    materialCatalog.Prune(generation, [this](Assets::MaterialID id, const CachedMaterialFile&) { return idToEntryMap.Contains(id); });
    textMaterialCatalog.Prune(generation, [](Assets::TextMaterialID, const CachedMaterialFile&) { return false; });
    materialCatalog.RebuildNames();
    textMaterialCatalog.RebuildNames();

    Core::Vector<Assets::MaterialID> goneMaterials(&memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    for (const auto& [id, mat] : materials) {
        if (!mat.bSynthesized && !materialCatalog.Contains(id)) { goneMaterials.PushBack(id); }
    }
    for (const Assets::MaterialID id : goneMaterials) { materials.Remove(id); }

    Core::Vector<Assets::TextMaterialID> goneTextMaterials(&memoryManager->AssetsScratch(), Core::AllocTag::AssetManager);
    for (const auto& [id, mat] : textMaterials) {
        if (!textMaterialCatalog.Contains(id)) { goneTextMaterials.PushBack(id); }
    }
    for (const Assets::TextMaterialID id : goneTextMaterials) { textMaterials.Remove(id); }
}

void MaterialManager::ScanMaterialFile(const Core::Path& path, uint32_t generation)
{
    Platform::ScopedFileMapping map(path);
    const auto header = map.data ? ReadWMaterialHeader(map.data, map.size) : std::nullopt;
    if (!header) {
        LOG_WARN(Asset, "Skipping {} - missing or invalid wmaterial header", path.c_str());
        return;
    }
    if (header->materialId == 0) {
        LOG_WARN(Asset, "Material '{}' has no id. Re-save it to fix", path.c_str());
        return;
    }

    const Assets::MaterialID id{header->materialId};
    const Core::InlineString<128> name{std::string_view{header->name, strnlen(header->name, WMATERIAL_NAME_LENGTH)}};
    const uint64_t contentVersion = Hash(map.data, map.size);
    const auto [file, bExisted, prevVersion] = materialCatalog.Stamp(id, StringID{name.c_str(), name.Size()}, generation, path);
    file.source = path;
    file.name = name;
    file.contentVersion = contentVersion;
    if (bExisted && prevVersion == contentVersion) { return; }
    
    // TEMPORARY: permanently loads every definition at scan. Moves behind an acquire in the material revamp, leaving Scan catalog-only.
    const Core::TextReader r(map.data + header->dataOffset, map.size - header->dataOffset);
    Assets::Material mat = Assets::DeserializeMaterial(r, path);
    mat.id = id;

    Assets::Material* existing = materials.Find(id);
    if (existing == nullptr) {
        materials[id] = mat;
        return;
    }

    if (unsavedMaterials.Contains(id)) {
        Toast(ctx, ToastLevel::Error, Core::InlineString<256>::Format("Material '%s' changed on disk while you had unsaved edits; your edits are kept, and saving overwrites the disk version", name.c_str()).c_str(), 0.0f);
        return;
    }

    // Changed on disk: re-apply through the update path so resolved textures and samplers follow.
    LOG_TRACE(Asset, "Material '{}' (id {:x}) changed on disk", name.c_str(), id.id);
    existing->name = mat.name;
    existing->sourcePath = mat.sourcePath;
    UpdateMutableMaterial(id, mat, false);
}

void MaterialManager::ScanTextMaterialFile(const Core::Path& path, uint32_t generation)
{
    Platform::ScopedFileMapping map(path);
    const auto header = map.data ? ReadWTextMaterialHeader(map.data, map.size) : std::nullopt;
    if (!header) {
        LOG_WARN(Asset, "Skipping {} - missing or invalid wtextmaterial header", path.c_str());
        return;
    }
    if (header->textMaterialId == 0) {
        LOG_WARN(Asset, "Text material '{}' has no id. Re-save it to fix", path.c_str());
        return;
    }

    const Assets::TextMaterialID id{header->textMaterialId};
    const Core::InlineString<128> name{std::string_view{header->name, strnlen(header->name, WTEXT_MATERIAL_NAME_LENGTH)}};
    const uint64_t contentVersion = Hash(map.data, map.size);
    const auto [file, bExisted, prevVersion] = textMaterialCatalog.Stamp(id, StringID{name.c_str(), name.Size()}, generation, path);
    file.source = path;
    file.name = name;
    file.contentVersion = contentVersion;
    if (bExisted && prevVersion == contentVersion) { return; }

    // TEMPORARY: permanently loads every definition at scan. Moves behind an acquire in the material revamp, leaving Scan catalog-only.
    const Core::TextReader r(map.data + header->dataOffset, map.size - header->dataOffset);
    Assets::TextMaterial mat = Assets::DeserializeTextMaterial(r, path);
    mat.id = id;

    Assets::TextMaterial* existing = textMaterials.Find(id);
    if (existing == nullptr) {
        textMaterials[id] = mat;
        return;
    }

    LOG_TRACE(Asset, "Text material '{}' (id {:x}) changed on disk", name.c_str(), id.id);
    existing->name = mat.name;
    existing->sourcePath = mat.sourcePath;
    UpdateTextMaterial(id, mat, false);
}

void MaterialManager::CreateTextMaterial(std::string_view name)
{
    const Core::Path matDir = Platform::GetAssetPath() / "text_materials";
    Platform::CreateDirectories(matDir.c_str());
    auto fileName = Core::InlineString(name);
    fileName.Append(".wtextmaterial");
    const Core::Path matPath = matDir / fileName.c_str();

    Assets::TextMaterial mat{};
    mat.id = Assets::TextMaterialID{Random::NextU64()};
    mat.name = Core::InlineString<128>(name);
    mat.sourcePath = matPath;

    WTextMaterialHeader header{};
    header.textMaterialId = mat.id.id;
    const auto nameLen = std::min(name.size(), WTEXT_MATERIAL_NAME_LENGTH - 1);
    memcpy(header.name, name.data(), nameLen);
    header.name[nameLen] = '\0';

    SaveTextMaterialFile(&memoryManager->AssetsScratch(), matPath, header, mat);

    textMaterials[mat.id] = mat;
    CachedMaterialFile& file = textMaterialCatalog.Stamp(mat.id, StringID{mat.name.c_str(), mat.name.Size()}, scanGeneration, matPath).entry;
    file.source = matPath;
    file.name = mat.name;
    textMaterialCatalog.RebuildNames();

    ctx->rescan.bMaterials.store(true, std::memory_order_release);
}

void MaterialManager::UpdateTextMaterial(Assets::TextMaterialID id, const Assets::TextMaterial& newMat, bool bSerialize)
{
    Assets::TextMaterial* mat = textMaterials.Find(id);
    if (!mat) { return; }

    mat->colorTint = newMat.colorTint;
    mat->outlineColor = newMat.outlineColor;
    mat->outlineWidth = newMat.outlineWidth;
    mat->shadowSoftness = newMat.shadowSoftness;
    mat->shadowOffset = newMat.shadowOffset;
    mat->shadowColor = newMat.shadowColor;

    if (bSerialize) {
        WTextMaterialHeader header{};
        header.textMaterialId = mat->id.id;
        const auto nameLen = std::min(mat->name.Size(), WTEXT_MATERIAL_NAME_LENGTH - 1);
        memcpy(header.name, mat->name.c_str(), nameLen);
        header.name[nameLen] = '\0';

        SaveTextMaterialFile(&memoryManager->AssetsScratch(), mat->sourcePath, header, *mat);
    }
}

bool MaterialManager::DeleteTextMaterial(Assets::TextMaterialID id)
{
    const Assets::TextMaterial* mat = textMaterials.Find(id);
    if (!mat) { return false; }

    if (Platform::FileExists(mat->sourcePath) && !Platform::MoveToRecycleBin(mat->sourcePath)) {
        LOG_ERROR(Asset, "Failed to delete text material '{}'", mat->sourcePath.c_str());
        return false;
    }

    textMaterialCatalog.Remove(id);
    textMaterialCatalog.RebuildNames();
    textMaterials.Remove(id);
    return true;
}


bool MaterialManager::RenameTextMaterial(Assets::TextMaterialID id, std::string_view newName)
{
    Assets::TextMaterial* mat = textMaterials.Find(id);
    if (!mat) { return false; }

    const StringID newSid(newName.data(), newName.size());
    if (textMaterialCatalog.FindByName(newSid).IsValid()) { return false; }

    mat->name = Core::InlineString<128>(newName);

    if (!mat->sourcePath.IsEmpty()) {
        Core::InlineString<256> newFileName(newName);
        newFileName.Append(".wtextmaterial");
        Core::Path newPath = mat->sourcePath.Parent() / newFileName.c_str();

        Platform::RenameFile(mat->sourcePath, newPath);
        mat->sourcePath = newPath;

        WTextMaterialHeader header{};
        header.textMaterialId = mat->id.id;
        const auto nameLen = std::min(newName.size(), WTEXT_MATERIAL_NAME_LENGTH - 1);
        memcpy(header.name, newName.data(), nameLen);
        header.name[nameLen] = '\0';

        SaveTextMaterialFile(&memoryManager->AssetsScratch(), newPath, header, *mat);
    }

    if (CachedMaterialFile* file = textMaterialCatalog.Find(id)) {
        file->name = mat->name;
        file->source = mat->sourcePath;
    }
    textMaterialCatalog.SetName(id, newSid);
    textMaterialCatalog.RebuildNames();
    return true;
}

Assets::TextMaterialID MaterialManager::FindTextMaterial(StringID name) const
{
    return textMaterialCatalog.FindByName(name);
}

const Assets::TextMaterial* MaterialManager::GetTextMaterial(Assets::TextMaterialID id) const
{
    return textMaterials.Find(id);
}

TextRenderMaterial MaterialManager::GetRenderTextMaterial(Assets::TextMaterialID id) const
{
    const Assets::TextMaterial* mat = textMaterials.Find(id);
    if (!mat) {
        return TextRenderMaterial{.colorTint = {1.0f, 1.0f, 1.0f, 1.0f}};
    }
    return TextRenderMaterial{
        .colorTint = mat->colorTint,
        .outlineColor = mat->outlineColor,
        .shadowColor = mat->shadowColor,
        .shadowOffset = mat->shadowOffset,
        .outlineWidth = mat->outlineWidth,
        .shadowSoftness = mat->shadowSoftness,
    };
}
} // Engine
