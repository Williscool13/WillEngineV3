//
// Created by William on 2025-12-15.
//

#include "asset_generator.h"

#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>

#include "asset_source_catalog.h"
#include "miscellaneous_asset_generate.h"
#include "stb_impl.h"
#include "hb_impl.h"
#include "bc7enc_rdo/bc_allocator.h"
#include "render/gpu_dispatcher.h"
#include "assets/resources/environment_map/environment_map_format.h"
#include "assets/resources/model/model_format.h"
#include "assets/resources/model/skinned_model_format.h"
#include "assets/resources/texture/texture_format.h"
#include "assets/resources/font/font_format.h"
#include "platform/file_utils.h"
#include "platform/thread_utils.h"
#include "render/pipelines/pipeline_manager.h"
#include "render/render_thread.h"


namespace Editor
{
static Core::TlsfAllocator* gBc7encAllocator = nullptr;

static void* Bc7encAlloc(size_t size)
{
    return gBc7encAllocator->Alloc(size, Core::AllocTag::Bc7enc);
}

static void Bc7encFree(void* ptr)
{
    gBc7encAllocator->Free(ptr);
}

AssetGenerator::AssetGenerator(Core::MemoryManager& memoryManager,
                               Render::VulkanContext* vulkanContext,
                               Render::RenderThread* renderThread,
                               Render::GPUDispatcher* gpuDispatcher,
                               enki::TaskScheduler* scheduler)
    : memoryManager(&memoryManager),
      vk(vulkanContext),
      renderThread(renderThread),
      gpuDispatcher(gpuDispatcher),
      scheduler(scheduler)
{
    SetStbImageAllocator(&memoryManager.AssetsScratch());
    SetHarfBuzzAllocator(&memoryManager.AssetsScratch());
    gBc7encAllocator = &memoryManager.AssetsScratch();
    bc_alloc::bc7enc_set_allocator(Bc7encAlloc, Bc7encFree);

    for (int32_t i = 0; i < MODEL_GENERATION_JOB_COUNT; ++i) {
        modelGenerateTasks[i].Initialize(
            &memoryManager,
            scheduler,
            this,
            &modelGenerationProgress[i],
            [this](bool success, ModelGenerateSlotHandle slotHandle) {
                OnModelGenerateComplete(success, slotHandle);
            }
        );
    }

    for (int32_t i = 0; i < TEXTURE_GENERATION_JOB_COUNT; ++i) {
        textureGenerateTasks[i].Initialize(
            scheduler,
            vulkanContext,
            renderThread->GetPipelineManager(),
            &memoryManager,
            this,
            [this](VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* submittedSignal) {
                ComputeQueueGPUDispatch(cmd, fence, submittedSignal);
            },
            [this](bool success, TextureGenerateSlotHandle slotHandle) {
                OnTextureGenerateComplete(success, slotHandle);
            }
        );
    }
    for (int32_t i = 0; i < FONT_GENERATION_JOB_COUNT; ++i) {
        fontGenerateTasks[i].Initialize(
            scheduler,
            &memoryManager,
            [this](bool success, FontGenerateSlotHandle slotHandle) {
                OnFontGenerateComplete(success, slotHandle);
            }
        );
    }
    for (int32_t i = 0; i < ENVIRONMENT_MAP_GENERATION_JOB_COUNT; ++i) {
        environmentMapeGenerateTasks[i].Initialize(
            scheduler,
            vulkanContext,
            renderThread->GetPipelineManager(),
            renderThread->GetResourceManager(),
            &memoryManager,
            [this](VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* submittedSignal) {
                ComputeQueueGPUDispatch(cmd, fence, submittedSignal);
            },
            [this](bool success, EnvironmentMapGenerateSlotHandle slotHandle) {
                OnEnvironmentGenerateComplete(success, slotHandle);
            }
        );
    }

    thisThread = std::jthread([this] { ThreadMain(); });
}

AssetGenerator::~AssetGenerator() = default;

void AssetGenerator::ThreadMain()
{
    ZoneScoped;
    tracy::SetThreadName("AssetGeneratorMain");
    Platform::SetThreadName("AssetGeneratorMain");

    scheduler->RegisterExternalTaskThread();

    while (!bShouldExit.load(std::memory_order_acquire)) {
        {
            ZoneScopedN("Process Model Generation Requests");
            ModelGenerateRequest req{};
            if (modelGenerateRequestQueue.try_dequeue(req)) {
                Core::Handle<StaticModelGenerateSlot> slotHandle = modelGenerateAllocator.Add();
                if (slotHandle.IsValid()) {
                    StaticModelGenerateSlot& task = modelGenerateTasks[slotHandle.index];
                    task.Launch(slotHandle, req.gltfPath, req.outputPath, req.textureOutputPath, req.modelId, req.contentVersion, req.bSkipExistingTextures, req.bSkinned);
                }
                else {
                    modelGenerateRequestQueue.enqueue(req);
                }
            }
        }

        const bool bGenPipelinesReady = renderThread->GetPipelineManager()->IsCategoryReady(Render::PipelineCategory::AssetGeneration);

        //
        if (bGenPipelinesReady) {
            ZoneScopedN("Process Texture Generation Requests");
            TextureGenerateRequest req{};
            if (textureGenerateRequestQueue.try_dequeue(req)) {
                Core::Handle<TextureGenerateSlot> slotHandle = textureGenerateAllocator.Add();
                if (slotHandle.IsValid()) {
                    TextureGenerateSlot& task = textureGenerateTasks[slotHandle.index];
                    if (req.sourcePixels.IsAllocated()) {
                        task.LaunchFromMemory(slotHandle, std::move(req.sourcePixels), req.sourceWidth, req.sourceHeight, req.sourceBytesPerPixel, req.outputPath, req.textureId, req.mipmapped,
                                              req.targetFormat, req.contentVersion, req.category, req.ownerModelId, req.ownerImageIndex, req.alphaCoverageCutoff);
                    }
                    else {
                        task.Launch(slotHandle, req.imagePath, req.outputPath, req.textureId, req.mipmapped, req.targetFormat, req.contentVersion, req.flipY, req.declaredName, req.recipeSource, req.category,
                                    req.ownerModelId, req.ownerImageIndex, req.alphaCoverageCutoff);
                    }
                }
                else {
                    textureGenerateRequestQueue.enqueue(std::move(req));
                }
            }
        }

        //
        if (bGenPipelinesReady) {
            ZoneScopedN("Process Environment Map Generation Requests")
            EnvironmentMapGenerateRequest req{};
            if (environmentMapGenerateRequestQueue.try_dequeue(req)) {
                Core::Handle<EnvironmentMapGenerateSlot> slotHandle = environmentMapGenerateAllocator.Add();
                if (slotHandle.IsValid()) {
                    EnvironmentMapGenerateSlot& task = environmentMapeGenerateTasks[slotHandle.index];
                    task.Launch(slotHandle, req.imagePath, req.outputPath, req.environmentMapId, req.contentVersion);
                }
                else {
                    environmentMapGenerateRequestQueue.enqueue(req);
                }
            }
        }

        if (bGenPipelinesReady) {
            ZoneScopedN("Process Probe Assemble Requests");
            ProbeAssembleRequest req{};
            if (probeAssembleRequestQueue.try_dequeue(req)) {
                Core::Handle<EnvironmentMapGenerateSlot> slotHandle = environmentMapGenerateAllocator.Add();
                if (slotHandle.IsValid()) {
                    EnvironmentMapGenerateSlot& task = environmentMapeGenerateTasks[slotHandle.index];
                    task.LaunchProbe(slotHandle, req.faces, req.captureSize, req.targetResolution, req.outputPath, req.environmentMapId, req.probeId, req.snapshot, req.contentVersion, req.radianceScale);
                }
                else {
                    probeAssembleRequestQueue.enqueue(std::move(req));
                }
            }
        }

        {
            ZoneScopedN("Process Font Generation Requests");
            FontGenerateRequest req{};
            if (fontGenerateRequestQueue.try_dequeue(req)) {
                Core::Handle<FontGenerateSlot> slotHandle = fontGenerateAllocator.Add();
                if (slotHandle.IsValid()) {
                    FontGenerateSlot& task = fontGenerateTasks[slotHandle.index];
                    task.Launch(slotHandle, req.ttfPath, req.outputPath, req.fontId, req.contentVersion);
                }
                else {
                    fontGenerateRequestQueue.enqueue(std::move(req));
                }
            }
        }

        if (!workSemaphore.TryAcquire()) {
            ZoneScopedN("Idle - Waiting for Work");
            workSemaphore.Acquire();
        }
    }
}

void AssetGenerator::BeginShutdown()
{
    bShouldExit.store(true, std::memory_order_release);
    Wake();
}

void AssetGenerator::Join()
{
    BeginShutdown();
    thisThread.join();
}

void AssetGenerator::TransferQueueGPUDispatch(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* submittedSignal) const
{
    gpuDispatcher->Enqueue(Render::DispatchChannel::Transfer, cmd, fence, submittedSignal);
}

void AssetGenerator::ComputeQueueGPUDispatch(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* submittedSignal) const
{
    gpuDispatcher->Enqueue(Render::DispatchChannel::Compute, cmd, fence, submittedSignal);
}

void AssetGenerator::RequestModelGenerate(const Core::Path& gltfPath, const Core::Path& outputPath, const Core::Path& textureOutputPath, bool bSkipExistingTextures, bool bSkinned)
{
    ZoneScoped;

    if (bShouldExit.load(std::memory_order_acquire)) {
        return;
    }
    uint64_t modelId = Random::NextU64();
    uint64_t contentVersion = 1;
    if (Platform::FileExists(outputPath)) {
        if (bSkinned) {
            if (auto header = Assets::ReadWSkinnedModelHeaderAnyVersion(outputPath)) {
                modelId = header->geometry.modelId;
                contentVersion = header->geometry.contentVersion + 1;
            }
        }
        else if (auto header = Assets::ReadWStaticModelHeaderAnyVersion(outputPath)) {
            modelId = header->modelId;
            contentVersion = header->contentVersion + 1;
        }
    }
    modelGenerateRequestQueue.enqueue({gltfPath, outputPath, textureOutputPath, modelId, contentVersion, bSkipExistingTextures, bSkinned});
    Wake();
}

Core::Path AssetGenerator::RequestSourceGenerate(const AssetSourceEntry& entry, const bool bSkipExistingModelTextures)
{
    const Core::Path output = AssetSourceCatalog::OutputPathFor(entry);
    if (output.IsEmpty()) {
        return {};
    }
    switch (entry.kind) {
        case AssetSourceKind::Model:
        {
            RequestModelGenerate(entry.sourcePath, output, AssetSourceCatalog::TextureOutputDirFor(entry), bSkipExistingModelTextures, entry.bSkinned);
            break;
        }
        case AssetSourceKind::Texture:
        {
            bool mips = true;
            bool flipY = true;
            DXGI_FORMAT format = DXGI_FORMAT_BC7_UNORM_SRGB;
            const Core::InlineString<256> stem(entry.sourcePath.Stem());
            constexpr std::string_view NORMAL_TOKENS[] = {"_nor", "_nrm", "_normal"};
            constexpr std::string_view LINEAR_TOKENS[] = {"_arm", "_orm", "_rough", "_metal", "_ao", "_disp", "_height", "_mask"};
            for (const std::string_view token : LINEAR_TOKENS) {
                if (stem.Contains(token, Core::CaseSensitivity::Insensitive)) { format = DXGI_FORMAT_BC7_UNORM; }
            }
            for (const std::string_view token : NORMAL_TOKENS) {
                if (stem.Contains(token, Core::CaseSensitivity::Insensitive)) { format = DXGI_FORMAT_BC5_UNORM; }
            }
            if (auto header = Assets::ReadWTextureHeaderAnyVersion(output); header && header->genSource[0] != '\0') {
                format = static_cast<DXGI_FORMAT>(header->genFormat);
                mips = header->bGenMips;
                flipY = header->bGenFlipY;
            }
            if (stem.View().starts_with("sprite_")) {
                flipY = false;
            }
            RequestTextureGenerateFromFile(entry.sourcePath, output, mips, format, flipY);
            break;
        }
        case AssetSourceKind::EnvironmentMap:
        {
            RequestEnvironmentMapGenerate(entry.sourcePath, output);
            break;
        }
        case AssetSourceKind::Font:
        {
            RequestFontGenerate(entry.sourcePath, output);
            break;
        }
    }
    return output;
}

AssetGenerator::RecoveredTextureIdentity AssetGenerator::RecoverTextureIdentity(const Core::Path& outputPath, uint64_t ownerModelId, uint32_t ownerImageIndex)
{
    RecoveredTextureIdentity out{Assets::TextureID{Random::NextU64()}};
    if (Platform::FileExists(outputPath)) {
        if (auto header = Assets::ReadWTextureHeaderAnyVersion(outputPath)) {
            out.id = Assets::TextureID{header->textureId};
            out.contentVersion = header->contentVersion + 1;
            out.declaredName = Core::InlineString<128>(header->name);
            out.recipeSource = Core::InlineString<256>(header->genSource);
        }
        return out;
    }
    if (ownerModelId != 0) {
        Core::Vector<Core::Path> files(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator);
        Platform::RecursiveDirectoryIterator(outputPath.Parent(), files);
        for (const Core::Path& path : files) {
            if (path.Extension() != ".wtexture") { continue; }
            auto header = Assets::ReadWTextureHeaderAnyVersion(path);
            if (header && header->ownerModelId == ownerModelId && header->ownerImageIndex == ownerImageIndex) {
                out.id = Assets::TextureID{header->textureId};
                out.contentVersion = header->contentVersion + 1;
                break;
            }
        }
    }
    return out;
}

Assets::TextureID AssetGenerator::RequestTextureGenerateFromFile(const Core::Path& imagePath, const Core::Path& outputPath, bool mipmapped, DXGI_FORMAT targetFormat, bool flipY, Assets::TextureCategory category,
                                                                 uint64_t ownerModelId, uint32_t ownerImageIndex, float alphaCoverageCutoff)
{
    ZoneScoped;
    if (bShouldExit.load(std::memory_order_acquire)) {
        return {};
    }
    const RecoveredTextureIdentity identity = RecoverTextureIdentity(outputPath, ownerModelId, ownerImageIndex);
    TextureGenerateRequest req{};
    req.outputPath = outputPath;
    req.textureId = identity.id;
    req.mipmapped = mipmapped;
    req.flipY = flipY;
    req.targetFormat = targetFormat;
    req.contentVersion = identity.contentVersion;
    req.declaredName = identity.declaredName;
    req.recipeSource = identity.recipeSource;
    req.category = category;
    req.ownerModelId = ownerModelId;
    req.ownerImageIndex = ownerImageIndex;
    req.alphaCoverageCutoff = alphaCoverageCutoff;
    req.imagePath = imagePath;
    textureGenerateRequestQueue.enqueue(std::move(req));
    Wake();
    return identity.id;
}

Assets::TextureID AssetGenerator::RequestTextureGenerateFromMemory(Core::HeapArray<uint8_t> pixels, uint32_t w, uint32_t h, uint32_t bytesPerPixel, const Core::Path& outputPath,
                                                                   bool mipmapped, DXGI_FORMAT targetFormat, Assets::TextureCategory category,
                                                                   uint64_t ownerModelId, uint32_t ownerImageIndex, float alphaCoverageCutoff)
{
    ZoneScoped;
    if (bShouldExit.load(std::memory_order_acquire)) {
        return {};
    }
    const RecoveredTextureIdentity identity = RecoverTextureIdentity(outputPath, ownerModelId, ownerImageIndex);
    TextureGenerateRequest req{};
    req.outputPath = outputPath;
    req.textureId = identity.id;
    req.mipmapped = mipmapped;
    req.targetFormat = targetFormat;
    req.contentVersion = identity.contentVersion;
    req.category = category;
    req.ownerModelId = ownerModelId;
    req.ownerImageIndex = ownerImageIndex;
    req.alphaCoverageCutoff = alphaCoverageCutoff;
    req.sourcePixels = std::move(pixels);
    req.sourceWidth = w;
    req.sourceHeight = h;
    req.sourceBytesPerPixel = bytesPerPixel;
    textureGenerateRequestQueue.enqueue(std::move(req));
    Wake();
    return identity.id;
}

void AssetGenerator::RequestEnvironmentMapGenerate(const Core::Path& hdriPath, const Core::Path& outputPath)
{
    ZoneScoped;

    if (bShouldExit.load(std::memory_order_acquire)) {
        return;
    }
    Assets::EnvironmentMapID id{Random::NextU64()};
    uint64_t contentVersion = 1;
    if (Platform::FileExists(outputPath)) {
        if (auto header = Assets::ReadWEnvMapHeaderAnyVersion(outputPath)) {
            id = Assets::EnvironmentMapID{header->environmentMapId};
            contentVersion = header->contentVersion + 1;
        }
    }
    environmentMapGenerateRequestQueue.enqueue({hdriPath, outputPath, id, contentVersion});
    Wake();
}

void AssetGenerator::RequestProbeAssemble(Core::HeapArray<uint16_t>* faces, uint32_t captureSize, uint32_t targetResolution, const Core::Path& outputPath, uint64_t probeId, const Assets::ProbeBakeSnapshot& snapshot, float radianceScale)
{
    ZoneScoped;

    if (bShouldExit.load(std::memory_order_acquire)) {
        return;
    }
    Assets::EnvironmentMapID id{Random::NextU64()};
    uint64_t contentVersion = 1;
    if (Platform::FileExists(outputPath)) {
        if (auto header = Assets::ReadWProbeHeaderAnyVersion(outputPath)) {
            id = Assets::EnvironmentMapID{header->environmentMapId};
            contentVersion = header->contentVersion + 1;
        }
    }

    ProbeAssembleRequest req{};
    for (uint32_t face = 0; face < 6; ++face) {
        req.faces[face] = std::move(faces[face]);
    }
    req.captureSize = captureSize;
    req.targetResolution = targetResolution;
    req.outputPath = outputPath;
    req.environmentMapId = id;
    req.probeId = probeId;
    req.snapshot = snapshot;
    req.contentVersion = contentVersion;
    req.radianceScale = radianceScale;
    probeAssembleRequestQueue.enqueue(std::move(req));
    Wake();
}


bool AssetGenerator::TryDequeueModelGenerateComplete(ModelGenerateComplete& outResult)
{
    return modelGenerateCompleteQueue.try_dequeue(outResult);
}

bool AssetGenerator::TryDequeueTextureGenerateComplete(TextureGenerateComplete& outResult)
{
    return textureGenerateCompleteQueue.try_dequeue(outResult);
}

bool AssetGenerator::TryDequeueCubemapGenerateComplete(EnvironmentMapGenerateComplete& outResult)
{
    return environmentMapGenerateCompleteQueue.try_dequeue(outResult);
}

void AssetGenerator::GenerateBRDFLUT(const Core::Path& outputFile)
{
    CreateBRDFLookupTable(memoryManager, outputFile, Assets::TextureID(Random::NextU64()), vk, renderThread->GetResourceManager(), renderThread->GetPipelineManager(),
                          [this](VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* submittedSignal) {
                              ComputeQueueGPUDispatch(cmd, fence, submittedSignal);
                          });
}

void AssetGenerator::GenerateSMAATextures(const Core::Path& parentDirectory)
{
    CreateSMAATextures(memoryManager,
                       parentDirectory / "smaa_area.wtexture",
                       parentDirectory / "smaa_search.wtexture",
                       Assets::TextureID(Random::NextU64()),
                       Assets::TextureID(Random::NextU64()));
}

void AssetGenerator::GenerateBlueNoiseTexture(const Core::Path& outputFile)
{
    CreateBlueNoiseTexture(memoryManager, outputFile, Assets::TextureID(Random::NextU64()));
}

void AssetGenerator::OnModelGenerateComplete(bool success, ModelGenerateSlotHandle slotHandle)
{
    ZoneScoped;

    if (!modelGenerateAllocator.IsValid(slotHandle)) {
        SPDLOG_ERROR("OnModelGenerateComplete called with invalid slot handle");
        return;
    }

    StaticModelGenerateSlot& task = modelGenerateTasks[slotHandle.index];
    modelGenerateCompleteQueue.enqueue({task.outputPath, Assets::ModelID{task.modelId}, success});

    if (success) {
        SPDLOG_INFO("Successfully generated model: {}", task.outputPath.c_str());
    }
    else {
        SPDLOG_ERROR("Failed to generate model: {}", task.outputPath.c_str());
    }

    task.Clear();
    bool removed = modelGenerateAllocator.Remove(slotHandle);
    assert(removed && "Failed to remove valid slot handle");

    Wake();
}

void AssetGenerator::OnTextureGenerateComplete(bool success, TextureGenerateSlotHandle slotHandle)
{
    ZoneScoped;

    if (!textureGenerateAllocator.IsValid(slotHandle)) {
        SPDLOG_ERROR("OnTextureGenerateComplete called with invalid slot handle");
        return;
    }

    TextureGenerateSlot& task = textureGenerateTasks[slotHandle.index];
    textureGenerateCompleteQueue.enqueue({task.outputPath, task.textureId, success});

    if (success) {
        SPDLOG_INFO("Successfully generated texture: {}", task.outputPath.c_str());
    }
    else {
        SPDLOG_ERROR("Failed to generate texture: {}", task.outputPath.c_str());
    }

    task.Clear();
    bool removed = textureGenerateAllocator.Remove(slotHandle);
    assert(removed && "Failed to remove valid slot handle");

    Wake();
}

void AssetGenerator::OnEnvironmentGenerateComplete(bool success, EnvironmentMapGenerateSlotHandle slotHandle)
{
    ZoneScoped;

    if (!environmentMapGenerateAllocator.IsValid(slotHandle)) {
        SPDLOG_ERROR("OnEnvironmentGenerateComplete called with invalid slot handle");
        return;
    }

    EnvironmentMapGenerateSlot& task = environmentMapeGenerateTasks[slotHandle.index];
    environmentMapGenerateCompleteQueue.enqueue({task.outputPath, task.environmentMapId, success});

    if (success) {
        SPDLOG_INFO("Successfully generated environment map: {}", task.outputPath.c_str());
    }
    else {
        SPDLOG_ERROR("Failed to generate environment map: {}", task.outputPath.c_str());
    }

    task.Clear();
    bool removed = environmentMapGenerateAllocator.Remove(slotHandle);
    assert(removed && "Failed to remove valid slot handle");

    Wake();
}

Assets::FontID AssetGenerator::RequestFontGenerate(const Core::Path& ttfPath, const Core::Path& outputPath)
{
    ZoneScoped;

    if (bShouldExit.load(std::memory_order_acquire)) {
        return {};
    }
    Assets::FontID id{Random::NextU64()};
    uint64_t contentVersion = 1;
    if (Platform::FileExists(outputPath)) {
        if (auto header = Assets::ReadWFontHeaderAnyVersion(outputPath)) {
            id = Assets::FontID{header->fontId};
            contentVersion = header->contentVersion + 1;
        }
    }
    fontGenerateRequestQueue.enqueue({ttfPath, outputPath, id, contentVersion});
    Wake();
    return id;
}

bool AssetGenerator::TryDequeueFontGenerateComplete(FontGenerateComplete& outResult)
{
    return fontGenerateCompleteQueue.try_dequeue(outResult);
}

void AssetGenerator::OnFontGenerateComplete(bool success, FontGenerateSlotHandle slotHandle)
{
    ZoneScoped;

    if (!fontGenerateAllocator.IsValid(slotHandle)) {
        SPDLOG_ERROR("OnFontGenerateComplete called with invalid slot handle");
        return;
    }

    FontGenerateSlot& task = fontGenerateTasks[slotHandle.index];
    fontGenerateCompleteQueue.enqueue({task.outputPath, task.fontId, success});

    if (success) {
        SPDLOG_INFO("Successfully generated font: {}", task.outputPath.c_str());
    }
    else {
        SPDLOG_ERROR("Failed to generate font: {}", task.outputPath.c_str());
    }

    task.Clear();
    bool removed = fontGenerateAllocator.Remove(slotHandle);
    assert(removed && "Failed to remove valid slot handle");

    Wake();
}

} // namespace Editor
