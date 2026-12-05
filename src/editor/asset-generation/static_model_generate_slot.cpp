//
// Created by William on 2026-02-02.
//

#include "static_model_generate_slot.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

#include <cgltf/cgltf.h>
#include <spdlog/spdlog.h>
#include <stb/stb_image.h>
#include <stb/stb_image_write.h>
#include <meshoptimizer/src/meshoptimizer.h>

#include "asset_generator.h"
#include "core/containers/fixed_map.h"
#include "core/containers/fixed_vector.h"
#include "utils/compression/compression.h"
#include "utils/logging/log.h"
#include "assets/resources/model/model_format.h"
#include "assets/resources/texture/texture_format.h"
#include "assets/resources/asset_binary.h"
#include "assets/asset_load_utils.h"
#include "assets/meshlet_lods.h"
#include "render/render_utils.h"
#include "render/shaders/constants_interop.h"
#include "platform/file_utils.h"
#include "tracy/Tracy.hpp"

namespace Editor
{
static void ApplyMaterialExtras(const cgltf_material& gltfMaterial, Assets::Material& mat, const Assets::MaterialTypeRegistry* types, const Core::Path& gltfPath);

/** ~200 bytes of BLAS scratch per triangle; keeps each primitive under Assets::BLAS_SCRATCH_SLOT_SIZE with driver margin. */
static constexpr uint32_t BLAS_SPLIT_TRIANGLE_TARGET = 16384;
// glTF emissive strength is unitless; strength 1 imports as 65536 nits
static constexpr float GLTF_EMISSIVE_STRENGTH_TO_NITS = 65536.0f;
static constexpr float SPEC_GLOSS_ROUGHNESS_FLOOR = 0.3f;
static constexpr uint32_t SPEC_GLOSS_CONVERT_WORKERS = 4;
static constexpr int32_t EMISSIVE_MASK_MAX_DIMENSION = 1024;
static constexpr uint8_t EMISSIVE_LIT_TEXEL_THRESHOLD = 16;
static constexpr float EMISSIVE_LIT_TRIANGLE_COVERAGE = 0.25f;
static constexpr uint32_t EMISSIVE_MAX_TRIANGLE_SUBDIVISIONS = 32;

static void ConvertSpecGlossToMetalRough(const uint8_t* src, int32_t w, int32_t h, float glossFactor, float specFactor, uint8_t* dst)
{
    constexpr float DIELECTRIC_SPECULAR = 0.04f;
    const size_t pixelCount = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t* s = src + i * 4;
        const float specular = static_cast<float>(std::max(std::max(s[0], s[1]), s[2])) / 255.0f * specFactor;
        const float roughness = 1.0f - static_cast<float>(s[3]) / 255.0f * glossFactor;
        const float metallic = glm::clamp((specular - DIELECTRIC_SPECULAR) / (1.0f - DIELECTRIC_SPECULAR), 0.0f, 1.0f);
        uint8_t* d = dst + i * 4;
        d[0] = 0;
        d[1] = static_cast<uint8_t>(roughness * 255.0f + 0.5f);
        d[2] = static_cast<uint8_t>(metallic * 255.0f + 0.5f);
        d[3] = 255;
    }
}

static void AppendPng(void* context, void* data, int size)
{
    Core::Vector<uint8_t>& out = *static_cast<Core::Vector<uint8_t>*>(context);
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    out.Append(bytes, bytes + size);
}

static bool ConvertSpecGlossImage(Core::TlsfAllocator* scratch, const Core::Path& parentPath, const RawImage& source, float glossFactor, float specFactor, const char* relName)
{
    int32_t w = source.w;
    int32_t h = source.h;
    int32_t channels = 0;
    unsigned char* stbiData = nullptr;
    const uint8_t* pixels = source.data.IsAllocated() ? source.data.Data() : nullptr;
    if (pixels == nullptr) {
        stbiData = stbi_load((parentPath / source.sourcePath.c_str()).c_str(), &w, &h, &channels, 4);
        pixels = stbiData;
    }
    if (pixels == nullptr) {
        SPDLOG_ERROR("Failed to load spec-gloss image {}", source.sourcePath.c_str());
        return false;
    }

    Core::HeapArray<uint8_t> converted(scratch, Core::AllocTag::AssetGenerator, static_cast<size_t>(w) * h * 4);
    ConvertSpecGlossToMetalRough(pixels, w, h, glossFactor, specFactor, converted.Data());
    if (stbiData) {
        stbi_image_free(stbiData);
    }

    Core::Vector<uint8_t> png(scratch, Core::AllocTag::AssetGenerator, 0);
    if (stbi_write_png_to_func(AppendPng, &png, w, h, 4, converted.Data(), w * 4) == 0) {
        SPDLOG_ERROR("Failed to encode converted spec-gloss image {}", source.sourcePath.c_str());
        return false;
    }
    if (!Platform::WriteFile(parentPath / relName, png.Data(), png.Size())) {
        SPDLOG_ERROR("Failed to write {}", relName);
        return false;
    }
    return true;
}

static uint32_t ComputeBlasSplitCount(uint32_t triangleCount, uint32_t remainingPrimitiveSlots)
{
    const uint32_t desired = (triangleCount + BLAS_SPLIT_TRIANGLE_TARGET - 1) / BLAS_SPLIT_TRIANGLE_TARGET;
    return std::clamp(desired, 1u, std::max(remainingPrimitiveSlots, 1u));
}

struct EmissiveMask
{
    Core::HeapArray<uint8_t> texels;
    int32_t w{0};
    int32_t h{0};
};

struct EmissiveSplit
{
    Core::HeapArray<uint8_t> triangleLit;
    uint32_t litTriangleCount{0};
    bool bAllUnlit{false};
};

/** Max-pools max(r, g, b) down to EMISSIVE_MASK_MAX_DIMENSION, so a lit texel is never averaged away. */
static bool BuildEmissiveMask(Core::TlsfAllocator* scratch, const Core::Path& parentPath, const RawImage& source, EmissiveMask& mask)
{
    int32_t w = source.w;
    int32_t h = source.h;
    int32_t channels = 0;
    unsigned char* stbiData = nullptr;
    const uint8_t* pixels = source.data.IsAllocated() ? source.data.Data() : nullptr;
    if (pixels == nullptr) {
        stbiData = stbi_load((parentPath / source.sourcePath.c_str()).c_str(), &w, &h, &channels, 4);
        pixels = stbiData;
    }
    if (pixels == nullptr) {
        SPDLOG_ERROR("Failed to load emissive image {}", source.sourcePath.c_str());
        return false;
    }

    const int32_t pool = (std::max(w, h) + EMISSIVE_MASK_MAX_DIMENSION - 1) / EMISSIVE_MASK_MAX_DIMENSION;
    mask.w = (w + pool - 1) / pool;
    mask.h = (h + pool - 1) / pool;
    mask.texels = Core::HeapArray<uint8_t>(scratch, Core::AllocTag::AssetGenerator, static_cast<size_t>(mask.w) * mask.h);
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            const uint8_t* s = pixels + (static_cast<size_t>(y) * w + x) * 4;
            uint8_t& d = mask.texels[static_cast<size_t>(y / pool) * mask.w + x / pool];
            d = std::max(d, std::max(std::max(s[0], s[1]), s[2]));
        }
    }
    if (stbiData) {
        stbi_image_free(stbiData);
    }
    return true;
}

static float WrapUv(float u, VkSamplerAddressMode mode)
{
    if (mode == VK_SAMPLER_ADDRESS_MODE_REPEAT) {
        return u - std::floor(u);
    }
    if (mode == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT) {
        const float t = u - 2.0f * std::floor(u * 0.5f);
        return t > 1.0f ? 2.0f - t : t;
    }
    return std::clamp(u, 0.0f, 1.0f);
}

static bool IsEmissiveTexelLit(const EmissiveMask& mask, const Assets::SamplerDesc& sampler, glm::vec2 uv)
{
    const int32_t x = std::min(static_cast<int32_t>(WrapUv(uv.x, sampler.addressModeU) * static_cast<float>(mask.w)), mask.w - 1);
    const int32_t y = std::min(static_cast<int32_t>(WrapUv(uv.y, sampler.addressModeV) * static_cast<float>(mask.h)), mask.h - 1);
    return mask.texels[static_cast<size_t>(y) * mask.w + x] >= EMISSIVE_LIT_TEXEL_THRESHOLD;
}

/** Lit when at least EMISSIVE_LIT_TRIANGLE_COVERAGE of a triangle's area samples are lit. Returns the lit count. */
static uint32_t ClassifyEmissiveTriangles(const EmissiveMask& mask, const Assets::SamplerDesc& sampler, const glm::vec4& uvTransform, const uint32_t* indices, uint32_t triangleCount, const float* uvs, uint8_t* triangleLit)
{
    const glm::vec2 texelScale{static_cast<float>(mask.w), static_cast<float>(mask.h)};
    uint32_t litTriangleCount = 0;
    for (uint32_t t = 0; t < triangleCount; ++t) {
        glm::vec2 uv[3];
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t v = indices[t * 3 + c];
            uv[c] = glm::vec2(uvs[v * 2 + 0], uvs[v * 2 + 1]) * glm::vec2(uvTransform.x, uvTransform.y) + glm::vec2(uvTransform.z, uvTransform.w);
        }
        const glm::vec2 edge01 = uv[1] - uv[0];
        const glm::vec2 edge02 = uv[2] - uv[0];
        const float longestEdge = std::max(std::max(glm::length(edge01 * texelScale), glm::length(edge02 * texelScale)), glm::length((uv[2] - uv[1]) * texelScale));
        const uint32_t n = std::clamp(static_cast<uint32_t>(std::ceil(longestEdge)), 1u, EMISSIVE_MAX_TRIANGLE_SUBDIVISIONS);
        const float step = 1.0f / static_cast<float>(n);

        uint32_t litSamples = 0;
        for (uint32_t i = 0; i < n; ++i) {
            for (uint32_t j = 0; j < n - i; ++j) {
                const float a = static_cast<float>(i);
                const float b = static_cast<float>(j);
                if (IsEmissiveTexelLit(mask, sampler, uv[0] + edge01 * ((a + 1.0f / 3.0f) * step) + edge02 * ((b + 1.0f / 3.0f) * step))) {
                    ++litSamples;
                }
                if (i + j + 1 < n && IsEmissiveTexelLit(mask, sampler, uv[0] + edge01 * ((a + 2.0f / 3.0f) * step) + edge02 * ((b + 2.0f / 3.0f) * step))) {
                    ++litSamples;
                }
            }
        }

        const bool bLit = static_cast<float>(litSamples) >= EMISSIVE_LIT_TRIANGLE_COVERAGE * static_cast<float>(n * n);
        triangleLit[t] = bLit ? 1 : 0;
        litTriangleCount += bLit ? 1u : 0u;
    }
    return litTriangleCount;
}

struct GltfParseArena
{
    uint8_t* base{nullptr};
    size_t capacity{0};
    size_t used{0};
    Core::TlsfAllocator* fallback{nullptr};
};

/**
 * An unindexed primitive draws its vertices in order.
 */
static cgltf_size PrimitiveIndexCount(const cgltf_primitive& p)
{
    if (p.indices != nullptr) { return p.indices->count; }
    const cgltf_accessor* positions = cgltf_find_accessor(&p, cgltf_attribute_type_position, 0);
    return positions != nullptr ? positions->count : 0;
}

static Core::HeapArray<uint32_t> UnpackPrimitiveIndices(Core::TlsfAllocator* scratch, const cgltf_primitive& p)
{
    const cgltf_size count = PrimitiveIndexCount(p);
    Core::HeapArray<uint32_t> indices(scratch, Core::AllocTag::AssetGenerator, count);
    if (p.indices != nullptr) {
        cgltf_accessor_unpack_indices(p.indices, indices.Data(), sizeof(uint32_t), count);
    }
    else {
        for (cgltf_size i = 0; i < count; ++i) {
            indices[i] = static_cast<uint32_t>(i);
        }
    }
    return indices;
}

/**
 * Sorted heaviest first, weights sum to 255.
 */
static Assets::SkinVertex QuantizeSkinVertex(const cgltf_uint (&joints)[Assets::MAX_SKIN_INFLUENCES], const float (&weights)[Assets::MAX_SKIN_INFLUENCES], cgltf_size jointCount)
{
    uint32_t order[Assets::MAX_SKIN_INFLUENCES]{};
    float valid[Assets::MAX_SKIN_INFLUENCES]{};
    float sum = 0.0f;
    for (uint32_t i = 0; i < Assets::MAX_SKIN_INFLUENCES; ++i) {
        order[i] = i;
        valid[i] = joints[i] < jointCount && weights[i] > 0.0f ? weights[i] : 0.0f;
        sum += valid[i];
    }
    std::stable_sort(order, order + Assets::MAX_SKIN_INFLUENCES, [&valid](uint32_t a, uint32_t b) { return valid[a] > valid[b]; });

    Assets::SkinVertex out{};
    if (sum <= 0.0f) {
        out.weights[0] = 255;
        return out;
    }

    int32_t total = 0;
    for (uint32_t i = 0; i < Assets::MAX_SKIN_INFLUENCES; ++i) {
        const uint32_t source = order[i];
        out.weights[i] = static_cast<uint8_t>(std::lround(valid[source] / sum * 255.0f));
        out.joints[i] = out.weights[i] > 0 ? static_cast<uint8_t>(joints[source]) : 0;
        total += out.weights[i];
    }
    out.weights[0] = static_cast<uint8_t>(out.weights[0] + (255 - total));
    return out;
}

static uint32_t SkinVertexInfluences(const Assets::SkinVertex& vertex)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < Assets::MAX_SKIN_INFLUENCES; ++i) { count += vertex.weights[i] > 0 ? 1 : 0; }
    return count;
}

static void* GltfArenaAlloc(void* user, cgltf_size size)
{
    auto* arena = static_cast<GltfParseArena*>(user);
    const size_t offset = (arena->used + 15) & ~size_t(15);
    if (offset + size <= arena->capacity) {
        arena->used = offset + size;
        return arena->base + offset;
    }
    return arena->fallback->Alloc(size, Core::AllocTag::AssetGenerator);
}

static void GltfArenaFree(void* user, void* ptr)
{
    if (ptr == nullptr) { return; }
    auto* arena = static_cast<GltfParseArena*>(user);
    const auto* p = static_cast<const uint8_t*>(ptr);
    if (p >= arena->base && p < arena->base + arena->capacity) { return; }
    arena->fallback->Free(ptr);
}

StaticModelGenerateSlot::StaticModelGenerateSlot() = default;

StaticModelGenerateSlot::~StaticModelGenerateSlot() = default;

void StaticModelGenerateSlot::Initialize(
    Core::MemoryManager* _memoryManager,
    enki::TaskScheduler* _scheduler,
    AssetGenerator* _generator,
    StaticModelGenerationProgress* _progress,
    Core::InlineFunction<void(bool success, ModelGenerateSlotHandle slotHandle)> notifyCallback)
{
    scheduler = _scheduler;
    generator = _generator;
    progress = _progress;
    memoryManager = _memoryManager;
    rawModel.Init(&memoryManager->AssetsScratch());
    rawSkin.Init(&memoryManager->AssetsScratch());
    _notifyCallback = std::move(notifyCallback);
}

void StaticModelGenerateSlot::Launch(ModelGenerateSlotHandle _slotHandle, const Core::Path& _gltfPath, const Core::Path& _outputPath, const Core::Path& _textureOutputPath, uint64_t _modelId, uint64_t _contentVersion, bool _bSkipExistingTextures,
                                     bool _bSkinned)
{
    bSkinned = _bSkinned;
    gltfPath = Core::Path{};
    slotHandle = _slotHandle;
    gltfPath = _gltfPath;
    outputPath = _outputPath;
    textureOutputPath = _textureOutputPath;
    modelId = _modelId;
    contentVersion = _contentVersion;
    bSkipExistingTextures = _bSkipExistingTextures;

    if (!task.GetIsComplete()) {
        scheduler->WaitforTask(&task);
    }

    task.taskSlot = this;
    scheduler->AddTaskSetToPipe(&task);
}

void StaticModelGenerateSlot::Clear()
{
    outputPath = Core::Path{};
    textureOutputPath = Core::Path{};
    rawModel.Reset();
    rawModel.Init(&memoryManager->AssetsScratch());
    rawSkin.Reset();
    rawSkin.Init(&memoryManager->AssetsScratch());
}

void StaticModelGenerateSlot::GenerateTask::ExecuteRange(enki::TaskSetPartition range, uint32_t threadNum)
{
    taskSlot->progress->loadingState.store(StaticModelGenerationProgress::LOADING_GLTF, std::memory_order_release);
    taskSlot->progress->value.store(0, std::memory_order_release);

    if (!taskSlot->LoadGltf()) {
        taskSlot->progress->loadingState.store(StaticModelGenerationProgress::FAILED, std::memory_order_release);
        taskSlot->progress->value.store(0, std::memory_order_release);
        taskSlot->_notifyCallback(false, taskSlot->slotHandle);
        return;
    }

    taskSlot->progress->loadingState.store(StaticModelGenerationProgress::WRITING_STATIC_MODEL, std::memory_order_release);
    taskSlot->progress->value.store(50, std::memory_order_release);

    if (!taskSlot->WriteStaticModel()) {
        taskSlot->progress->loadingState.store(StaticModelGenerationProgress::FAILED, std::memory_order_release);
        taskSlot->progress->value.store(0, std::memory_order_release);
        taskSlot->_notifyCallback(false, taskSlot->slotHandle);
        return;
    }

    taskSlot->progress->loadingState.store(StaticModelGenerationProgress::SUCCESS, std::memory_order_release);
    taskSlot->progress->value.store(100, std::memory_order_release);
    taskSlot->_notifyCallback(true, taskSlot->slotHandle);
}

bool StaticModelGenerateSlot::LoadGltf()
{
    ZoneScopedN("LoadGltf");

    int32_t _progress = 0;
    int32_t stepDiff = 50 / 9;

    Platform::ScopedFileMapping gltfMapping(gltfPath);
    if (gltfMapping.data == nullptr) {
        LOG_ERROR(Asset, "Failed to map glTF file: {}", gltfPath.c_str());
        return false;
    }

    uint64_t jsonSize = gltfMapping.size;
    if (gltfMapping.size >= 16 && memcmp(gltfMapping.data, "glTF", 4) == 0) {
        uint32_t jsonChunkLength = 0;
        memcpy(&jsonChunkLength, gltfMapping.data + 12, sizeof(jsonChunkLength));
        jsonSize = jsonChunkLength;
    }
    const size_t arenaBytes = static_cast<size_t>(jsonSize) * 3 + (2ull << 20);
    Core::HeapArray<uint8_t> parseArenaStorage(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, arenaBytes);
    GltfParseArena parseArena{parseArenaStorage.Data(), parseArenaStorage.Size(), 0, &memoryManager->AssetsScratch()};

    cgltf_options options{};
    options.memory.alloc_func = GltfArenaAlloc;
    options.memory.free_func = GltfArenaFree;
    options.memory.user_data = &parseArena;

    cgltf_data* gltfData = nullptr;
    const cgltf_result parseResult = cgltf_parse(&options, gltfMapping.data, gltfMapping.size, &gltfData);
    if (parseResult != cgltf_result_success) {
        LOG_ERROR(Asset, "Failed to parse glTF file ({}): cgltf result {}", gltfPath.Filename(), static_cast<int>(parseResult));
        return false;
    }

    struct GltfGuard
    {
        cgltf_data* data;
        ~GltfGuard() { cgltf_free(data); }
    } gltfGuard{gltfData};

    const cgltf_result bufferResult = cgltf_load_buffers(&options, gltfData, gltfPath.c_str());
    if (bufferResult != cgltf_result_success) {
        LOG_ERROR(Asset, "Failed to load glTF buffers ({}): cgltf result {}", gltfPath.Filename(), static_cast<int>(bufferResult));
        return false;
    }

    const cgltf_data& gltf = *gltfData;
    if (bSkinned && !ValidateSkin(gltf)) {
        return false;
    }
    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order_release);

    rawModel.name = Core::InlineString<128>(gltfPath.Filename());

    // Samplers
    if (gltf.samplers_count > 0) {
        rawModel.samplerInfos = Core::HeapArray<Assets::SamplerDesc>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.samplers_count);
        for (size_t i = 0; i < gltf.samplers_count; ++i) {
            const cgltf_sampler& gltfSampler = gltf.samplers[i];
            rawModel.samplerInfos[i].maxLod = VK_LOD_CLAMP_NONE;
            rawModel.samplerInfos[i].minLod = 0;
            rawModel.samplerInfos[i].magFilter = ExtractFilter(gltfSampler.mag_filter != cgltf_filter_type_undefined ? gltfSampler.mag_filter : cgltf_filter_type_nearest);
            rawModel.samplerInfos[i].minFilter = ExtractMinFilter(gltfSampler.min_filter != cgltf_filter_type_undefined ? gltfSampler.min_filter : cgltf_filter_type_nearest);
            rawModel.samplerInfos[i].mipmapMode = ExtractMipmapMode(gltfSampler.min_filter != cgltf_filter_type_undefined ? gltfSampler.min_filter : cgltf_filter_type_linear);
            rawModel.samplerInfos[i].addressModeU = ExtractAddressMode(gltfSampler.wrap_s);
            rawModel.samplerInfos[i].addressModeV = ExtractAddressMode(gltfSampler.wrap_t);
        }
    }

    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order_release);


    struct SpecGlossConvert
    {
        int32_t sourceImage;
        float glossFactor;
        float specFactor;
    };
    Core::Vector<SpecGlossConvert> specGlossConverts(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, 0);
    Core::HeapArray<int32_t> specGlossImageIndex;
    if (gltf.materials_count > 0) {
        specGlossImageIndex = Core::HeapArray<int32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.materials_count);
    }
    for (size_t i = 0; i < gltf.materials_count; ++i) {
        specGlossImageIndex[i] = -1;
        const cgltf_material& gltfMaterial = gltf.materials[i];
        if (!gltfMaterial.has_pbr_specular_glossiness || gltfMaterial.pbr_metallic_roughness.metallic_roughness_texture.texture != nullptr) { continue; }
        const cgltf_pbr_specular_glossiness& sg = gltfMaterial.pbr_specular_glossiness;
        if (sg.specular_glossiness_texture.texture == nullptr || sg.specular_glossiness_texture.texture->image == nullptr) { continue; }
        const SpecGlossConvert convert{
            static_cast<int32_t>(sg.specular_glossiness_texture.texture->image - gltf.images),
            sg.glossiness_factor,
            glm::max(glm::max(sg.specular_factor[0], sg.specular_factor[1]), sg.specular_factor[2])};
        int32_t found = -1;
        for (size_t c = 0; c < specGlossConverts.Size(); ++c) {
            const SpecGlossConvert& existing = specGlossConverts[c];
            if (existing.sourceImage == convert.sourceImage && existing.glossFactor == convert.glossFactor && existing.specFactor == convert.specFactor) {
                found = static_cast<int32_t>(c);
                break;
            }
        }
        if (found < 0) {
            found = static_cast<int32_t>(specGlossConverts.Size());
            specGlossConverts.PushBack(convert);
        }
        specGlossImageIndex[i] = static_cast<int32_t>(gltf.images_count) + found;
    }

    if (gltf.images_count > 0) {
        rawModel.images = Core::HeapArray<RawImage>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.images_count + specGlossConverts.Size());

        // MEM: stbi does allocs with malloc/free. I cba to use its custom macro overrides
        unsigned char* stbiData = nullptr;
        const uint8_t* embeddedBlob = nullptr;
        size_t embeddedBlobSize = 0;
        void* base64Blob = nullptr;
        int32_t width;
        int32_t height;
        int32_t nrChannels;
        bool bSuccessfullyProcessedImage = false;
        Core::Path parentPath = gltfPath.Parent();
        for (size_t i = 0; i < gltf.images_count; ++i) {
            const cgltf_image& gltfImage = gltf.images[i];

            if (gltfImage.buffer_view != nullptr) {
                const cgltf_buffer_view& bufferView = *gltfImage.buffer_view;
                if (bufferView.buffer->data != nullptr) {
                    embeddedBlob = static_cast<const uint8_t*>(bufferView.buffer->data) + bufferView.offset;
                    embeddedBlobSize = bufferView.size;
                }
            }
            else if (gltfImage.uri != nullptr && strncmp(gltfImage.uri, "data:", 5) == 0) {
                const char* comma = strchr(gltfImage.uri, ',');
                if (comma != nullptr) {
                    const char* b64 = comma + 1;
                    const size_t b64Len = strlen(b64);
                    size_t decodedSize = b64Len / 4 * 3;
                    if (b64Len >= 2) {
                        if (b64[b64Len - 1] == '=') { decodedSize--; }
                        if (b64[b64Len - 2] == '=') { decodedSize--; }
                    }
                    if (cgltf_load_buffer_base64(&options, decodedSize, b64, &base64Blob) == cgltf_result_success) {
                        embeddedBlob = static_cast<const uint8_t*>(base64Blob);
                        embeddedBlobSize = decodedSize;
                    }
                }
            }
            else if (gltfImage.uri != nullptr) {
                if (strstr(gltfImage.uri, "://") != nullptr) {
                    LOG_ERROR(Asset, "Loading non-local files is not currently supported.");
                }
                else {
                    char uriBuf[512];
                    const size_t uriLen = std::min(strlen(gltfImage.uri), sizeof(uriBuf) - 1);
                    memcpy(uriBuf, gltfImage.uri, uriLen);
                    uriBuf[uriLen] = '\0';
                    cgltf_decode_uri(uriBuf);
                    const std::string_view uriPath{uriBuf};

                    const size_t dotPos = uriPath.rfind('.');
                    const std::string_view ext = dotPos != std::string_view::npos ? uriPath.substr(dotPos) : std::string_view{};
                    const std::string_view stem = uriPath.substr(0, dotPos != std::string_view::npos ? dotPos : uriPath.size());
                    // Skip DDS
                    const bool bForceFallback = (ext == ".dds" || ext == ".DDS");

                    Core::Path candidate = parentPath / uriPath;
                    if (!bForceFallback && Platform::FileExists(candidate)) {
                        rawModel.images[i].sourcePath = Core::InlinePath<256>{uriPath};
                    }
                    else {
                        constexpr std::string_view altExts[] = {".png", ".jpg", ".jpeg", ".tga"};
                        for (const std::string_view altExt : altExts) {
                            Core::InlineString<512> altUri{stem};
                            altUri.Append(altExt);
                            if (Platform::FileExists(parentPath / altUri.c_str())) {
                                rawModel.images[i].sourcePath = Core::InlinePath<256>{altUri.View()};
                                break;
                            }
                        }
                    }
                    stbiData = nullptr;
                }
            }

            if (embeddedBlob != nullptr && embeddedBlobSize > 30) {
                const std::string_view strData(reinterpret_cast<const char*>(embeddedBlob), std::min(size_t(100), embeddedBlobSize));
                if (strData.find("https://git-lfs.github.com/spec") != std::string_view::npos) {
                    LOG_ERROR(Asset, "Git LFS pointer detected. Run `git lfs pull` to retrieve files.");
                    embeddedBlob = nullptr;
                    embeddedBlobSize = 0;
                }
            }

            if (embeddedBlob != nullptr) {
                const bool bPng = embeddedBlobSize > 8 && embeddedBlob[0] == 0x89 && embeddedBlob[1] == 'P' && embeddedBlob[2] == 'N' && embeddedBlob[3] == 'G';
                const bool bJpg = embeddedBlobSize > 3 && embeddedBlob[0] == 0xFF && embeddedBlob[1] == 0xD8 && embeddedBlob[2] == 0xFF;
                if (bPng || bJpg) {
                    char indexBuf[16];
                    *std::to_chars(indexBuf, indexBuf + sizeof(indexBuf), i).ptr = '\0';
                    Core::InlineString<300> relName(".extracted/");
                    relName.Append(gltfPath.Stem());
                    relName.Append("_texture_");
                    relName.Append(indexBuf);
                    relName.Append(bPng ? ".png" : ".jpg");
                    if (Platform::WriteFile(parentPath / relName.c_str(), embeddedBlob, embeddedBlobSize)) {
                        rawModel.images[i].sourcePath = Core::InlinePath<256>{relName.View()};
                    }
                }
                if (rawModel.images[i].sourcePath.IsEmpty()) {
                    stbiData = stbi_load_from_memory(embeddedBlob, static_cast<int>(embeddedBlobSize), &width, &height, &nrChannels, 4);
                }
                embeddedBlob = nullptr;
                embeddedBlobSize = 0;
            }

            if (base64Blob != nullptr) {
                options.memory.free_func(options.memory.user_data, base64Blob);
                base64Blob = nullptr;
            }

            if (stbiData) {
                rawModel.images[i].w = width;
                rawModel.images[i].h = height;
                rawModel.images[i].bpp = 4;
                size_t size = width * height * 4;
                rawModel.images[i].data = Core::HeapArray<uint8_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, size);
                memcpy(rawModel.images[i].data.Data(), stbiData, size);
                stbi_image_free(stbiData);
                stbiData = nullptr;
                bSuccessfullyProcessedImage = true;
            }
            else if (!rawModel.images[i].sourcePath.IsEmpty()) {
                bSuccessfullyProcessedImage = true;
            }

            if (!bSuccessfullyProcessedImage) {
                rawModel.images = {};
                SPDLOG_ERROR("Mismatch of loaded images and expected images in the gltf");
                return false;
            }
        }

        if (!bSuccessfullyProcessedImage) {
            rawModel.images = {};
            SPDLOG_ERROR("Mismatch of loaded images and expected images in the gltf");
            return false;
        }

        if (!specGlossConverts.IsEmpty()) {
            struct ConvertTask : enki::ITaskSet
            {
                Core::TlsfAllocator* scratch{nullptr};
                const Core::Path* parentPath{nullptr};
                std::string_view stem;
                const SpecGlossConvert* converts{nullptr};
                RawImage* images{nullptr};
                size_t firstOutput{0};
                std::atomic<bool> bFailed{false};

                void ExecuteRange(enki::TaskSetPartition range, uint32_t) override
                {
                    for (uint32_t c = range.start; c < range.end; ++c) {
                        const SpecGlossConvert& convert = converts[c];
                        char indexBuf[16];
                        *std::to_chars(indexBuf, indexBuf + sizeof(indexBuf), c).ptr = '\0';
                        Core::InlineString<300> relName(".extracted/");
                        relName.Append(stem);
                        relName.Append("_specgloss_");
                        relName.Append(indexBuf);
                        relName.Append(".png");
                        if (!ConvertSpecGlossImage(scratch, *parentPath, images[convert.sourceImage], convert.glossFactor, convert.specFactor, relName.c_str())) {
                            bFailed.store(true, std::memory_order_relaxed);
                            continue;
                        }
                        images[firstOutput + c].sourcePath = Core::InlinePath<256>{relName.View()};
                    }
                }
            };

            stbi_write_png_compression_level = 1;
            ConvertTask task{};
            task.scratch = &memoryManager->AssetsScratch();
            task.parentPath = &parentPath;
            task.stem = gltfPath.Stem();
            task.converts = specGlossConverts.Data();
            task.images = rawModel.images.Data();
            task.firstOutput = gltf.images_count;
            task.m_SetSize = static_cast<uint32_t>(specGlossConverts.Size());
            // Bounds partitions, and so images in flight, to SPEC_GLOSS_CONVERT_WORKERS
            task.m_MinRange = (task.m_SetSize + SPEC_GLOSS_CONVERT_WORKERS - 1) / SPEC_GLOSS_CONVERT_WORKERS;
            scheduler->AddTaskSetToPipe(&task);
            scheduler->WaitforTask(&task);
            if (task.bFailed.load(std::memory_order_relaxed)) {
                rawModel.images = {};
                return false;
            }
        }
    }

    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order_release);

    // Materials
    if (gltf.materials_count > 0) {
        rawModel.materials = Core::HeapArray<Assets::Material>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.materials_count);
        for (int32_t i = 0; i < static_cast<int32_t>(gltf.materials_count); ++i) {
            char indexBuf[16];
            const auto [ptr, ec] = std::to_chars(indexBuf, indexBuf + sizeof(indexBuf), i);
            *ptr = '\0';

            rawModel.materials[i] = {};
            rawModel.materials[i].name = rawModel.name;
            rawModel.materials[i].name.Append("_material_");
            rawModel.materials[i].name.Append(indexBuf);
            // mat.id             not relevant for model-based materials
            // mat.sourcePath     not relevant for model-based materials
            // mat.pipelineID = ; not yet used, but will likely just point to the ID of the "generic lit shader"
            rawModel.materials[i].bSynthesized = true;
            rawModel.materials[i].props = ExtractMaterial(gltf, gltf.materials[i], specGlossImageIndex[i]);
            ApplyMaterialExtras(gltf.materials[i], rawModel.materials[i], generator->GetMaterialTypes(), gltfPath);
        }
    }

    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order::release);

    Core::Vector<Vec3> allPositions(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, 0);
    // Meshes
    if (gltf.meshes_count > 0) {
        rawModel.allMeshes = Core::HeapArray<Assets::MeshInformation>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.meshes_count);

        size_t gltfPrimitiveCount = 0;
        for (size_t m = 0; m < gltf.meshes_count; ++m) {
            gltfPrimitiveCount += gltf.meshes[m].primitives_count;
        }
        Core::HeapArray<EmissiveSplit> emissiveSplits;
        if (gltfPrimitiveCount > 0) {
            emissiveSplits = Core::HeapArray<EmissiveSplit>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltfPrimitiveCount);
        }
        Core::HeapArray<EmissiveMask> emissiveMasks;
        if (gltf.images_count > 0) {
            emissiveMasks = Core::HeapArray<EmissiveMask>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.images_count);
        }
        Core::HeapArray<int32_t> nonEmissiveMaterialIndex;
        if (gltf.materials_count > 0) {
            nonEmissiveMaterialIndex = Core::HeapArray<int32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.materials_count);
            for (int32_t& index : nonEmissiveMaterialIndex) {
                index = -1;
            }
        }
        uint32_t nonEmissiveMaterialCount = 0;
        uint32_t emissiveSplitCount = 0;
        const Core::Path emissiveParentPath = gltfPath.Parent();

        size_t totalPrimitives = 0;
        size_t gltfPrimitiveOrdinal = 0;
        for (size_t m = 0; m < gltf.meshes_count; ++m) {
            const cgltf_mesh& mesh = gltf.meshes[m];
            uint32_t meshPrimitives = 0;
            for (size_t primIndex = 0; primIndex < mesh.primitives_count; ++primIndex) {
                const cgltf_primitive& p = mesh.primitives[primIndex];
                EmissiveSplit& emissiveSplit = emissiveSplits[gltfPrimitiveOrdinal++];
                const uint32_t triangleCount = static_cast<uint32_t>(PrimitiveIndexCount(p) / 3);

                const cgltf_accessor* uvAccessor = nullptr;
                for (size_t a = 0; a < p.attributes_count; ++a) {
                    if (p.attributes[a].type == cgltf_attribute_type_texcoord && p.attributes[a].index == 0) {
                        uvAccessor = p.attributes[a].data;
                    }
                }

                const int32_t materialIndex = p.material != nullptr ? static_cast<int32_t>(p.material - gltf.materials) : -1;
                bool bEmissiveTextured = false;
                if (materialIndex >= 0 && uvAccessor != nullptr && triangleCount > 0) {
                    const MaterialProperties& props = rawModel.materials[materialIndex].props;
                    const float emissiveIntensity = props.emissiveFactor.w * std::max(std::max(props.emissiveFactor.x, props.emissiveFactor.y), props.emissiveFactor.z);
                    bEmissiveTextured = emissiveIntensity > 0.0f && props.textureImageIndices.w >= 0;
                }

                if (bEmissiveTextured && !bSkinned) {
                    const MaterialProperties& props = rawModel.materials[materialIndex].props;
                    EmissiveMask& mask = emissiveMasks[props.textureImageIndices.w];
                    if (!mask.texels.IsAllocated() && !BuildEmissiveMask(&memoryManager->AssetsScratch(), emissiveParentPath, rawModel.images[props.textureImageIndices.w], mask)) {
                        return false;
                    }
                    const int32_t samplerIndex = props.textureSamplerIndices.w;
                    const Assets::SamplerDesc sampler = samplerIndex >= 0 && samplerIndex < static_cast<int32_t>(rawModel.samplerInfos.Size()) ? rawModel.samplerInfos[samplerIndex] : Assets::SamplerDesc{};

                    Core::HeapArray<uint32_t> indices = UnpackPrimitiveIndices(&memoryManager->AssetsScratch(), p);
                    Core::HeapArray<float> uvs(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, uvAccessor->count * 2);
                    cgltf_accessor_unpack_floats(uvAccessor, uvs.Data(), uvAccessor->count * 2);
                    Core::HeapArray<uint8_t> triangleLit(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, triangleCount);
                    const uint32_t litTriangleCount = ClassifyEmissiveTriangles(mask, sampler, props.emissiveUvTransform, indices.Data(), triangleCount, uvs.Data(), triangleLit.Data());

                    const bool bMixed = litTriangleCount > 0 && litTriangleCount < triangleCount;
                    if (bMixed && meshPrimitives + 2 > Assets::MAX_PRIMITIVES_PER_MESH) {
                        LOG_WARN(Asset, "Emissive split skipped, mesh '{}' is out of primitive slots: primitive {} stays a whole light ({} of {} triangles lit)", mesh.name != nullptr ? mesh.name : "", primIndex, litTriangleCount, triangleCount);
                    }
                    else if (litTriangleCount < triangleCount) {
                        if (nonEmissiveMaterialIndex[materialIndex] < 0) {
                            nonEmissiveMaterialIndex[materialIndex] = static_cast<int32_t>(gltf.materials_count + nonEmissiveMaterialCount);
                            ++nonEmissiveMaterialCount;
                        }
                        ++emissiveSplitCount;
                        if (bMixed) {
                            emissiveSplit.triangleLit = std::move(triangleLit);
                            emissiveSplit.litTriangleCount = litTriangleCount;
                        }
                        else {
                            emissiveSplit.bAllUnlit = true;
                        }
                        LOG_WARN(Asset, "Emissive split: mesh '{}' primitive {} material {}: {} of {} triangles emit", mesh.name != nullptr ? mesh.name : "", primIndex, materialIndex, litTriangleCount, triangleCount);
                    }
                }

                const bool bSplit = emissiveSplit.triangleLit.IsAllocated();
                const uint32_t partTriangles[2] = {bSplit ? emissiveSplit.litTriangleCount : triangleCount, bSplit ? triangleCount - emissiveSplit.litTriangleCount : 0u};
                for (uint32_t part = 0; part < (bSplit ? 2u : 1u); ++part) {
                    const uint32_t remaining = meshPrimitives < Assets::MAX_PRIMITIVES_PER_MESH ? Assets::MAX_PRIMITIVES_PER_MESH - meshPrimitives : 0;
                    const uint32_t splitCount = bSkinned ? 1u : ComputeBlasSplitCount(partTriangles[part], remaining);
                    meshPrimitives += splitCount;
                    totalPrimitives += splitCount;
                }
            }
        }

        if (nonEmissiveMaterialCount > 0) {
            Core::HeapArray<Assets::Material> materials(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.materials_count + nonEmissiveMaterialCount);
            for (size_t i = 0; i < gltf.materials_count; ++i) {
                materials[i] = std::move(rawModel.materials[i]);
            }
            for (size_t i = 0; i < gltf.materials_count; ++i) {
                if (nonEmissiveMaterialIndex[i] < 0) { continue; }
                Assets::Material& nonEmissive = materials[nonEmissiveMaterialIndex[i]];
                nonEmissive = materials[i];
                nonEmissive.name.Append("_nonemissive");
                nonEmissive.props.emissiveFactor = glm::vec4(0.0f, 0.0f, 0.0f, nonEmissive.props.emissiveFactor.w);
                nonEmissive.props.emissiveUvTransform = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
                nonEmissive.props.textureImageIndices.w = -1;
                nonEmissive.props.textureSamplerIndices.w = -1;
            }
            rawModel.materials = std::move(materials);
            LOG_WARN(Asset, "{}: {} primitives declared emissive by material but masked by texture; {} non-emissive material copies added", gltfPath.Filename(), emissiveSplitCount, nonEmissiveMaterialCount);
        }
        emissiveMasks = {};

        rawModel.primitives = Core::HeapArray<Primitive>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, totalPrimitives);
        int32_t currentPrimitiveIndex = -1;
        gltfPrimitiveOrdinal = 0;
        for (size_t meshIndex = 0; meshIndex < gltf.meshes_count; ++meshIndex) {
            const cgltf_mesh& mesh = gltf.meshes[meshIndex];

            Assets::MeshInformation& meshOutput = rawModel.allMeshes[meshIndex];
            meshOutput.name = Core::InlineString<64>(mesh.name != nullptr ? mesh.name : "");

            for (size_t primIndex = 0; primIndex < mesh.primitives_count; ++primIndex) {
                const cgltf_primitive& p = mesh.primitives[primIndex];

                int32_t materialIndex{-1};
                bool bHasTransparent = false;
                Core::HeapArray<uint32_t> sourceIndices;
                Core::HeapArray<Assets::FullVertex> sourceVertices;
                Core::HeapArray<Assets::SkinVertex> sourceSkin;

                // Extract accessor data
                {
                    if (p.material != nullptr) {
                        materialIndex = static_cast<int32_t>(p.material - gltf.materials);
                        bHasTransparent = (static_cast<Assets::MaterialType>(rawModel.materials[materialIndex].props.alphaProperties.y) == Assets::MaterialType::BLEND);
                    }

                    sourceIndices = UnpackPrimitiveIndices(&memoryManager->AssetsScratch(), p);

                    const cgltf_accessor* posAccessor = nullptr;
                    const cgltf_accessor* normalAccessor = nullptr;
                    const cgltf_accessor* tangentAccessor = nullptr;
                    const cgltf_accessor* uvAccessor = nullptr;
                    const cgltf_accessor* colorAccessor = nullptr;
                    const cgltf_accessor* jointsAccessors[2]{};
                    const cgltf_accessor* weightsAccessors[2]{};
                    for (size_t a = 0; a < p.attributes_count; ++a) {
                        const cgltf_attribute& attr = p.attributes[a];
                        switch (attr.type) {
                            case cgltf_attribute_type_joints: if (attr.index < 2) { jointsAccessors[attr.index] = attr.data; }
                                break;
                            case cgltf_attribute_type_weights: if (attr.index < 2) { weightsAccessors[attr.index] = attr.data; }
                                break;
                            case cgltf_attribute_type_position: posAccessor = attr.data;
                                break;
                            case cgltf_attribute_type_normal: normalAccessor = attr.data;
                                break;
                            case cgltf_attribute_type_tangent: tangentAccessor = attr.data;
                                break;
                            case cgltf_attribute_type_texcoord: if (attr.index == 0) { uvAccessor = attr.data; }
                                break;
                            case cgltf_attribute_type_color: if (attr.index == 0) { colorAccessor = attr.data; }
                                break;
                            default: break;
                        }
                    }

                    // POSITION (REQUIRED)
                    sourceVertices = Core::HeapArray<Assets::FullVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, posAccessor->count);
                    Core::HeapArray<float> attrScratch(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, posAccessor->count * 4);

                    cgltf_accessor_unpack_floats(posAccessor, attrScratch.Data(), posAccessor->count * 3);
                    for (size_t v = 0; v < posAccessor->count; ++v) {
                        sourceVertices[v] = {};
                        sourceVertices[v].position = Vec3{attrScratch[v * 3 + 0], attrScratch[v * 3 + 1], attrScratch[v * 3 + 2]};
                        sourceVertices[v].color = {1.0f, 1.0f, 1.0f, 1.0f};
                        sourceVertices[v].normal = {0.0f, 0.0f, 1.0f};
                        sourceVertices[v].tangent = {1.0f, 0.0f, 0.0f, 1.0f};
                    }

                    // NORMALS
                    if (normalAccessor != nullptr) {
                        cgltf_accessor_unpack_floats(normalAccessor, attrScratch.Data(), normalAccessor->count * 3);
                        for (size_t v = 0; v < normalAccessor->count; ++v) {
                            sourceVertices[v].normal = {attrScratch[v * 3 + 0], attrScratch[v * 3 + 1], attrScratch[v * 3 + 2]};
                        }
                    }

                    // TANGENTS
                    if (tangentAccessor != nullptr) {
                        cgltf_accessor_unpack_floats(tangentAccessor, attrScratch.Data(), tangentAccessor->count * 4);
                        for (size_t v = 0; v < tangentAccessor->count; ++v) {
                            sourceVertices[v].tangent = {attrScratch[v * 4 + 0], attrScratch[v * 4 + 1], attrScratch[v * 4 + 2], attrScratch[v * 4 + 3]};
                        }
                    }

                    if (bSkinned) {
                        sourceSkin = Core::HeapArray<Assets::SkinVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, posAccessor->count);
                        const bool bSecondSet = jointsAccessors[1] != nullptr && weightsAccessors[1] != nullptr;
                        for (size_t v = 0; v < posAccessor->count; ++v) {
                            cgltf_uint joints[Assets::MAX_SKIN_INFLUENCES]{};
                            float weights[Assets::MAX_SKIN_INFLUENCES]{};
                            cgltf_accessor_read_uint(jointsAccessors[0], v, joints, 4);
                            cgltf_accessor_read_float(weightsAccessors[0], v, weights, 4);
                            if (bSecondSet) {
                                cgltf_accessor_read_uint(jointsAccessors[1], v, joints + 4, 4);
                                cgltf_accessor_read_float(weightsAccessors[1], v, weights + 4, 4);
                            }
                            sourceSkin[v] = QuantizeSkinVertex(joints, weights, gltf.skins[0].joints_count);
                        }
                    }

                    // UV (raw float tiling UVs may go far below -1; only normalized accessors get the snorm floor)
                    if (uvAccessor != nullptr) {
                        cgltf_accessor_unpack_floats(uvAccessor, attrScratch.Data(), uvAccessor->count * 2);
                        const float uvFloor = uvAccessor->normalized ? -1.0f : -FLT_MAX;
                        for (size_t v = 0; v < uvAccessor->count; ++v) {
                            sourceVertices[v].uv = {std::max(attrScratch[v * 2 + 0], uvFloor), std::max(attrScratch[v * 2 + 1], uvFloor)};
                        }
                    }

                    // VERTEX COLOR
                    if (colorAccessor != nullptr) {
                        const size_t numComponents = cgltf_num_components(colorAccessor->type);
                        if (numComponents == 3 || numComponents == 4) {
                            cgltf_accessor_unpack_floats(colorAccessor, attrScratch.Data(), colorAccessor->count * numComponents);
                            for (size_t v = 0; v < colorAccessor->count; ++v) {
                                const float alpha = numComponents == 4 ? attrScratch[v * 4 + 3] : 1.0f;
                                sourceVertices[v].color = {attrScratch[v * numComponents + 0], attrScratch[v * numComponents + 1], attrScratch[v * numComponents + 2], alpha};
                            }
                        }
                    }

                    // No normals = Generate flat normals (glTF spec)
                    if (normalAccessor == nullptr) {
                        const size_t cornerCount = sourceIndices.Size();
                        auto flatVertices = Core::HeapArray<Assets::FullVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, cornerCount);
                        Core::HeapArray<Assets::SkinVertex> flatSkin;
                        if (bSkinned) { flatSkin = Core::HeapArray<Assets::SkinVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, cornerCount); }
                        for (size_t t = 0; t + 2 < cornerCount; t += 3) {
                            const Vec3& a = sourceVertices[sourceIndices[t + 0]].position;
                            const Vec3& b = sourceVertices[sourceIndices[t + 1]].position;
                            const Vec3& c = sourceVertices[sourceIndices[t + 2]].position;
                            const Vec3 face = glm::cross(b - a, c - a);
                            const float length = glm::length(face);
                            const Vec3 normal = length > 0.0f ? face / length : Vec3(0.0f, 0.0f, 1.0f);
                            for (size_t k = t; k < t + 3; ++k) {
                                flatVertices[k] = sourceVertices[sourceIndices[k]];
                                flatVertices[k].normal = normal;
                                if (bSkinned) { flatSkin[k] = sourceSkin[sourceIndices[k]]; }
                                sourceIndices[k] = static_cast<uint32_t>(k);
                            }
                        }
                        sourceVertices = std::move(flatVertices);
                        if (bSkinned) { sourceSkin = std::move(flatSkin); }
                    }
                }

                assert(sourceIndices.IsAllocated());
                assert(sourceVertices.IsAllocated());

                const EmissiveSplit& emissiveSplit = emissiveSplits[gltfPrimitiveOrdinal++];
                const int32_t emissiveMaterialIndex = materialIndex;
                if (emissiveSplit.bAllUnlit) {
                    materialIndex = nonEmissiveMaterialIndex[emissiveMaterialIndex];
                }
                const uint32_t partCount = emissiveSplit.triangleLit.IsAllocated() ? 2u : 1u;
                Core::HeapArray<uint32_t> unsplitIndices;
                if (partCount == 2) {
                    unsplitIndices = std::move(sourceIndices);
                }

                for (uint32_t part = 0; part < partCount; ++part) {
                if (partCount == 2) {
                    const bool bLitPart = part == 0;
                    const size_t unsplitTriangleCount = unsplitIndices.Size() / 3;
                    const size_t partTriangleCount = bLitPart ? emissiveSplit.litTriangleCount : unsplitTriangleCount - emissiveSplit.litTriangleCount;
                    sourceIndices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, partTriangleCount * 3);
                    size_t written = 0;
                    for (size_t t = 0; t < unsplitTriangleCount; ++t) {
                        if ((emissiveSplit.triangleLit[t] != 0) != bLitPart) { continue; }
                        memcpy(sourceIndices.Data() + written, unsplitIndices.Data() + t * 3, 3 * sizeof(uint32_t));
                        written += 3;
                    }
                    materialIndex = bLitPart ? emissiveMaterialIndex : nonEmissiveMaterialIndex[emissiveMaterialIndex];
                }

                const uint32_t sourceTriangleCount = static_cast<uint32_t>(sourceIndices.Size() / 3);
                const size_t usedPrimitiveSlots = meshOutput.primitiveProperties.Size();
                const uint32_t remainingPrimitiveSlots = usedPrimitiveSlots < Assets::MAX_PRIMITIVES_PER_MESH ? Assets::MAX_PRIMITIVES_PER_MESH - static_cast<uint32_t>(usedPrimitiveSlots) : 0;
                const uint32_t splitCount = bSkinned ? 1u : ComputeBlasSplitCount(sourceTriangleCount, remainingPrimitiveSlots);

                if (splitCount > 1) {
                    ZoneScopedN("Spatial Sort Triangles");
                    auto sortedIndices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, sourceIndices.Size());
                    meshopt_spatialSortTriangles(
                        sortedIndices.Data(),
                        sourceIndices.Data(),
                        sourceIndices.Size(),
                        &sourceVertices[0].position.x,
                        sourceVertices.Size(),
                        sizeof(Assets::FullVertex)
                    );
                    sourceIndices = std::move(sortedIndices);
                }

                for (uint32_t split = 0; split < splitCount; ++split) {
                    const size_t splitTriangleStart = (static_cast<size_t>(sourceTriangleCount) * split) / splitCount;
                    const size_t splitTriangleEnd = (static_cast<size_t>(sourceTriangleCount) * (split + 1)) / splitCount;

                    currentPrimitiveIndex++;
                    Primitive& primitiveData = rawModel.primitives[currentPrimitiveIndex];
                    primitiveData.bHasTransparent = bHasTransparent;

                    Core::HeapArray<uint32_t> primitiveIndices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, (splitTriangleEnd - splitTriangleStart) * 3);
                    memcpy(primitiveIndices.Data(), sourceIndices.Data() + splitTriangleStart * 3, primitiveIndices.Size() * sizeof(uint32_t));
                    Core::HeapArray<Assets::FullVertex> primitiveVertices;
                    Core::HeapArray<Assets::SkinVertex> primitiveSkin;

                    // Optimize Vertex and Index Buffer.
                    {
                        ZoneScopedN("Optimize Mesh");


                        size_t indexCount = primitiveIndices.Size();
                        size_t vertexCount = sourceVertices.Size();
                        auto remap = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, vertexCount);

                        size_t uniqueVertices;
                        //
                        {
                            ZoneScopedN("Generate Vertex Remap");
                            if (bSkinned) {
                                const meshopt_Stream streams[2] = {
                                    {sourceVertices.Data(), sizeof(Assets::FullVertex), sizeof(Assets::FullVertex)},
                                    {sourceSkin.Data(), sizeof(Assets::SkinVertex), sizeof(Assets::SkinVertex)},
                                };
                                uniqueVertices = meshopt_generateVertexRemapMulti(remap.Data(), primitiveIndices.Data(), indexCount, vertexCount, streams, 2);
                            }
                            else {
                                uniqueVertices = meshopt_generateVertexRemap(
                                    remap.Data(),
                                    primitiveIndices.Data(),
                                    indexCount,
                                    sourceVertices.Data(),
                                    vertexCount,
                                    sizeof(Assets::FullVertex));
                            }
                        }
                        //
                        {
                            ZoneScopedN("Remap Buffers");
                            auto remappedIndices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, primitiveIndices.Size());;
                            meshopt_remapIndexBuffer(
                                remappedIndices.Data(),
                                primitiveIndices.Data(),
                                primitiveIndices.Size(),
                                remap.Data());

                            auto remappedVertices = Core::HeapArray<Assets::FullVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, uniqueVertices);
                            meshopt_remapVertexBuffer(
                                remappedVertices.Data(),
                                sourceVertices.Data(),
                                sourceVertices.Size(),
                                sizeof(Assets::FullVertex),
                                remap.Data()
                            );

                            primitiveIndices = std::move(remappedIndices);
                            primitiveVertices = std::move(remappedVertices);

                            if (bSkinned) {
                                primitiveSkin = Core::HeapArray<Assets::SkinVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, uniqueVertices);
                                meshopt_remapVertexBuffer(primitiveSkin.Data(), sourceSkin.Data(), sourceSkin.Size(), sizeof(Assets::SkinVertex), remap.Data());
                            }
                        }
                        //
                        {
                            ZoneScopedN("Optimize Vertex Cache");
                            meshopt_optimizeVertexCache(
                                primitiveIndices.Data(),
                                primitiveIndices.Data(),
                                primitiveIndices.Size(),
                                primitiveVertices.Size()
                            );
                        }
                        //
                        {
                            ZoneScopedN("Optimize Overdraw");
                            meshopt_optimizeOverdraw(
                                primitiveIndices.Data(),
                                primitiveIndices.Data(),
                                primitiveIndices.Size(),
                                &primitiveVertices[0].position.x,
                                primitiveVertices.Size(),
                                sizeof(Assets::FullVertex),
                                1.05f
                            );
                        }
                        //
                        {
                            ZoneScopedN("Optimize Vertex Fetch");
                            if (bSkinned) {
                                auto fetchRemap = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, primitiveVertices.Size());
                                const size_t fetchedVertices = meshopt_optimizeVertexFetchRemap(fetchRemap.Data(), primitiveIndices.Data(), primitiveIndices.Size(), primitiveVertices.Size());
                                meshopt_remapIndexBuffer(primitiveIndices.Data(), primitiveIndices.Data(), primitiveIndices.Size(), fetchRemap.Data());
                                auto fetchedVertexData = Core::HeapArray<Assets::FullVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, fetchedVertices);
                                meshopt_remapVertexBuffer(fetchedVertexData.Data(), primitiveVertices.Data(), primitiveVertices.Size(), sizeof(Assets::FullVertex), fetchRemap.Data());
                                auto fetchedSkin = Core::HeapArray<Assets::SkinVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, fetchedVertices);
                                meshopt_remapVertexBuffer(fetchedSkin.Data(), primitiveSkin.Data(), primitiveSkin.Size(), sizeof(Assets::SkinVertex), fetchRemap.Data());
                                primitiveVertices = std::move(fetchedVertexData);
                                primitiveSkin = std::move(fetchedSkin);
                            }
                            else {
                                meshopt_optimizeVertexFetch(
                                    primitiveVertices.Data(),
                                    primitiveIndices.Data(),
                                    primitiveIndices.Size(),
                                    primitiveVertices.Data(),
                                    primitiveVertices.Size(),
                                    sizeof(Assets::FullVertex)
                                );
                            }
                        }
                    }


                    auto primitiveBounds = Assets::CalculateMeshBounds(primitiveVertices);
                    primitiveData.boundingSphere = {primitiveBounds.sphere.center, primitiveBounds.sphere.radius};
                    primitiveData.boundingBoxMin = primitiveBounds.aabb.min;
                    primitiveData.boundingBoxMax = primitiveBounds.aabb.max;

                    // All LODs draw from the same "source vertex buffer".
                    // Perhaps with LOD streaming this needs to change
                    uint32_t vertexOffset = rawModel.vertices.Size();
                    rawModel.vertices.Resize(rawModel.vertices.Size() + primitiveVertices.Size());
                    Assets::CompressVertices(scheduler, primitiveVertices.Data(), static_cast<uint32_t>(primitiveVertices.Size()), primitiveBounds, rawModel.vertices.Data() + vertexOffset);
                    allPositions.Reserve(allPositions.Size() + primitiveVertices.Size());
                    for (const auto& v : primitiveVertices) {
                        allPositions.PushBack(v.position);
                    }
                    if (bSkinned) {
                        rawSkin.skinVertices.Append(primitiveSkin.Data(), primitiveSkin.Data() + primitiveSkin.Size());
                        rawSkin.primitiveRanges.PushBack({vertexOffset, static_cast<uint32_t>(primitiveVertices.Size())});
                    }

                    const uint32_t lodLevels = bSkinned ? 1u : LOD_COUNT;
                    Assets::MeshletLods lods;
                    Assets::BuildMeshletLods(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, Core::Span<const Assets::FullVertex>(primitiveVertices.Data(), primitiveVertices.Size()),
                                             std::move(primitiveIndices), lodLevels, lods);

                    primitiveData.indexOffset = static_cast<uint32_t>(rawModel.indices.Size());
                    rawModel.indices.Reserve(rawModel.indices.Size() + lods[0].indexCount);
                    for (uint32_t i = 0; i < lods[0].indexCount; ++i) {
                        rawModel.indices.PushBack(lods[0].indices[i] + vertexOffset);
                    }

                    for (size_t lod = 0; lod < LOD_COUNT; ++lod) {
                        if (lod >= lodLevels) {
                            primitiveData.meshletOffset[lod] = primitiveData.meshletOffset[0];
                            primitiveData.meshletCount[lod] = primitiveData.meshletCount[0];
                            continue;
                        }
                        const Assets::MeshletLod& level = lods[lod];
                        primitiveData.meshletOffset[lod] = static_cast<int32_t>(rawModel.meshlets.Size());
                        primitiveData.meshletCount[lod] = static_cast<int32_t>(level.meshletCount);

                        uint32_t meshletVertexOffset = rawModel.meshletVertices.Size();
                        uint32_t meshletTrianglesOffset = rawModel.meshletTriangles.Size();

                        rawModel.meshletVertices.Reserve(rawModel.meshletVertices.Size() + level.meshletVertexCount);
                        for (uint32_t i = 0; i < level.meshletVertexCount; ++i) {
                            rawModel.meshletVertices.PushBack(level.meshletVertices[i]);
                        }

                        rawModel.meshletTriangles.Reserve(rawModel.meshletTriangles.Size() + level.meshletTriangleCount);
                        for (uint32_t i = 0; i < level.meshletTriangleCount; ++i) {
                            rawModel.meshletTriangles.PushBack(level.meshletTriangles[i]);
                        }

                        //
                        {
                            ZoneScopedN("ComputeMeshletBounds");
                            for (uint32_t m = 0; m < level.meshletCount; ++m) {
                                const auto& meshlet = level.meshlets[m];
                                meshopt_Bounds bounds = meshopt_computeMeshletBounds(
                                    &level.meshletVertices[meshlet.vertex_offset],
                                    &level.meshletTriangles[meshlet.triangle_offset],
                                    meshlet.triangle_count,
                                    reinterpret_cast<const float*>(primitiveVertices.Data()),
                                    primitiveVertices.Size(),
                                    sizeof(Assets::FullVertex)
                                );

                                rawModel.meshlets.PushBack({
                                    .meshletBoundingSphere = Vec4(
                                        bounds.center[0], bounds.center[1], bounds.center[2],
                                        bounds.radius
                                    ),
                                    .coneApex = Vec3(bounds.cone_apex[0], bounds.cone_apex[1], bounds.cone_apex[2]),
                                    .coneCutoff = bounds.cone_cutoff,

                                    .coneAxis = Vec3(bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2]),
                                    .vertexOffset = vertexOffset,

                                    .meshletVertexOffset = meshletVertexOffset + meshlet.vertex_offset,
                                    .meshletTriangleOffset = meshletTrianglesOffset + meshlet.triangle_offset,
                                    .meshletVertexCount = meshlet.vertex_count,
                                    .meshletTriangleCount = meshlet.triangle_count,
                                });
                            }
                        }
                    }

                    meshOutput.primitiveProperties.PushBack({static_cast<uint32_t>(currentPrimitiveIndex), materialIndex});
                }
                }
            }
        }
    }


    rawModel.modelBounds = Assets::ComputeBounds(allPositions);

    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order::release);

    // Nodes
    rawModel.nodes = Core::HeapArray<Assets::Node>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.nodes_count);
    for (size_t i = 0; i < gltf.nodes_count; ++i) {
        const cgltf_node& node = gltf.nodes[i];

        Assets::Node& outputNode = rawModel.nodes[i];
        outputNode.name = Core::InlineString<64>(node.name != nullptr ? node.name : "");

        if (node.mesh != nullptr) {
            outputNode.meshIndex = static_cast<int>(node.mesh - gltf.meshes);
        }

        if (node.has_matrix) {
            glm::mat4 glmMatrix;
            for (int col = 0; col < 4; ++col) {
                for (int row = 0; row < 4; ++row) {
                    glmMatrix[col][row] = node.matrix[col * 4 + row];
                }
            }

            outputNode.localTranslation = glm::vec3(glmMatrix[3]);
            outputNode.localRotation = glm::quat_cast(glmMatrix);
            outputNode.localScale = glm::vec3(
                glm::length(glm::vec3(glmMatrix[0])),
                glm::length(glm::vec3(glmMatrix[1])),
                glm::length(glm::vec3(glmMatrix[2]))
            );
        }
        else {
            outputNode.localTranslation = {node.translation[0], node.translation[1], node.translation[2]};
            outputNode.localRotation = {node.rotation[3], node.rotation[0], node.rotation[1], node.rotation[2]};
            outputNode.localScale = {node.scale[0], node.scale[1], node.scale[2]};
        }
    }

    for (size_t i = 0; i < gltf.nodes_count; i++) {
        for (size_t c = 0; c < gltf.nodes[i].children_count; ++c) {
            rawModel.nodes[gltf.nodes[i].children[c] - gltf.nodes].parent = static_cast<uint32_t>(i);
        }
    }
    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order::release);

    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order::release);

    // Node processing
    auto nodeRemap = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, gltf.nodes_count);
    TopologicalSortNodes(rawModel.nodes, nodeRemap);
    for (size_t i = 0; i < rawModel.nodes.Size(); ++i) {
        uint32_t depth = 0;
        uint32_t currentParent = rawModel.nodes[i].parent;

        while (currentParent != ~0u) {
            depth++;
            currentParent = rawModel.nodes[currentParent].parent;
        }

        rawModel.nodes[i].depth = depth;
    }
    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order::release);

    if (bSkinned) {
        LoadSkin(gltf, nodeRemap);
        LoadAnimations(gltf, nodeRemap);
    }
    _progress += stepDiff;
    progress->value.store(_progress, std::memory_order::release);
    return true;
}

bool StaticModelGenerateSlot::ValidateSkin(const cgltf_data& gltf) const
{
    if (gltf.skins_count == 0) {
        LOG_ERROR(Asset, "{}: skinned source has no skin", gltfPath.Filename());
        return false;
    }
    if (gltf.skins_count > 1) {
        LOG_WARN(Asset, "{}: {} skins, only the first is imported", gltfPath.Filename(), gltf.skins_count);
    }
    const cgltf_skin& skin = gltf.skins[0];
    if (skin.joints_count == 0 || skin.joints_count > Assets::MAX_SKIN_JOINTS) {
        LOG_ERROR(Asset, "{}: skin has {} joints, supported 1 to {}", gltfPath.Filename(), skin.joints_count, Assets::MAX_SKIN_JOINTS);
        return false;
    }
    for (size_t n = 0; n < gltf.nodes_count; ++n) {
        const cgltf_node& node = gltf.nodes[n];
        if (node.mesh == nullptr) { continue; }
        if (node.skin != &gltf.skins[0]) {
            LOG_ERROR(Asset, "{}: mesh node '{}' is not skinned by the first skin; a skinned source holds only skinned meshes", gltfPath.Filename(), node.name != nullptr ? node.name : "");
            return false;
        }
    }
    for (size_t m = 0; m < gltf.meshes_count; ++m) {
        const cgltf_mesh& mesh = gltf.meshes[m];
        for (size_t p = 0; p < mesh.primitives_count; ++p) {
            bool bJoints = false;
            bool bWeights = false;
            for (size_t a = 0; a < mesh.primitives[p].attributes_count; ++a) {
                const cgltf_attribute& attr = mesh.primitives[p].attributes[a];
                bJoints |= attr.type == cgltf_attribute_type_joints && attr.index == 0;
                bWeights |= attr.type == cgltf_attribute_type_weights && attr.index == 0;
                if (attr.type == cgltf_attribute_type_joints && attr.index == 2) {
                    LOG_WARN(Asset, "{}: mesh '{}' primitive {} has more than {} influences per vertex; the rest are dropped", gltfPath.Filename(), mesh.name != nullptr ? mesh.name : "", p,
                             Assets::MAX_SKIN_INFLUENCES);
                }
            }
            if (!bJoints || !bWeights) {
                LOG_ERROR(Asset, "{}: mesh '{}' primitive {} has no JOINTS_0 or WEIGHTS_0", gltfPath.Filename(), mesh.name != nullptr ? mesh.name : "", p);
                return false;
            }
        }
    }
    return true;
}

void StaticModelGenerateSlot::LoadSkin(const cgltf_data& gltf, Core::Span<const uint32_t> oldToNew)
{
    const cgltf_skin& skin = gltf.skins[0];
    rawSkin.joints = Core::HeapArray<Assets::SkinJoint>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, skin.joints_count);

    bool bWarnedScale = false;
    for (size_t j = 0; j < skin.joints_count; ++j) {
        Assets::SkinJoint& joint = rawSkin.joints[j];
        joint = {};
        joint.node = oldToNew[skin.joints[j] - gltf.nodes];
        rawModel.nodes[joint.node].inverseBindIndex = static_cast<uint32_t>(j);

        if (skin.inverse_bind_matrices == nullptr) { continue; }
        float m[16];
        cgltf_accessor_read_float(skin.inverse_bind_matrices, j, m, 16);
        const glm::vec3 axes[3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
        const glm::vec3 scale{glm::length(axes[0]), glm::length(axes[1]), glm::length(axes[2])};
        const float uniformScale = (scale.x + scale.y + scale.z) / 3.0f;
        const float spread = std::max(std::max(scale.x, scale.y), scale.z) - std::min(std::min(scale.x, scale.y), scale.z);
        const bool bMirrored = glm::dot(glm::cross(axes[0], axes[1]), axes[2]) < 0.0f;
        if ((spread > uniformScale * 1e-3f || bMirrored) && !bWarnedScale) {
            LOG_WARN(Asset, "{}: joint {} inverse bind has non-uniform or mirrored scale ({}, {}, {}); imported as uniform {}", gltfPath.Filename(), j, scale.x, scale.y, scale.z, uniformScale);
            bWarnedScale = true;
        }
        const glm::mat3 rotation{axes[0] / scale.x, axes[1] / scale.y, axes[2] / scale.z};
        joint.inverseBind.rotation = glm::normalize(glm::quat_cast(rotation));
        joint.inverseBind.translation = {m[12], m[13], m[14]};
        joint.inverseBind.scale = uniformScale;
    }

    for (const Assets::Node& node : rawModel.nodes) {
        const Vec3 s = node.localScale;
        const float spread = std::max(std::max(s.x, s.y), s.z) - std::min(std::min(s.x, s.y), s.z);
        if (spread > std::abs(s.x) * 1e-3f) {
            LOG_WARN(Asset, "{}: node '{}' has non-uniform scale ({}, {}, {}); skinning applies its average", gltfPath.Filename(), node.name.c_str(), s.x, s.y, s.z);
            break;
        }
    }
}

void StaticModelGenerateSlot::LoadAnimations(const cgltf_data& gltf, Core::Span<const uint32_t> oldToNew)
{
    bool bWarnedCubic = false;
    bool bWarnedWeights = false;
    for (size_t a = 0; a < gltf.animations_count; ++a) {
        const cgltf_animation& animation = gltf.animations[a];
        Assets::AnimationClip clip{};
        if (animation.name != nullptr && animation.name[0] != '\0') {
            const size_t copyLen = std::min(strlen(animation.name), Assets::ANIMATION_CLIP_NAME_LENGTH - 1);
            memcpy(clip.name, animation.name, copyLen);
        }
        else {
            Core::InlineString<Assets::ANIMATION_CLIP_NAME_LENGTH> name{"clip_"};
            char indexBuf[16];
            *std::to_chars(indexBuf, indexBuf + sizeof(indexBuf), a).ptr = '\0';
            name.Append(indexBuf);
            memcpy(clip.name, name.c_str(), name.Size());
        }
        clip.channelOffset = rawSkin.channels.Size();

        for (size_t c = 0; c < animation.channels_count; ++c) {
            const cgltf_animation_channel& source = animation.channels[c];
            if (source.target_node == nullptr || source.sampler == nullptr) { continue; }

            Assets::AnimationChannel channel{};
            switch (source.target_path) {
                case cgltf_animation_path_type_translation: channel.path = Assets::AnimationPath::Translation;
                    break;
                case cgltf_animation_path_type_rotation: channel.path = Assets::AnimationPath::Rotation;
                    break;
                case cgltf_animation_path_type_scale: channel.path = Assets::AnimationPath::Scale;
                    break;
                default: {
                    if (!bWarnedWeights) {
                        LOG_WARN(Asset, "{}: clip '{}' animates morph weights, skipped", gltfPath.Filename(), clip.name);
                        bWarnedWeights = true;
                    }
                    continue;
                }
            }

            const cgltf_animation_sampler& sampler = *source.sampler;
            const bool bCubic = sampler.interpolation == cgltf_interpolation_type_cubic_spline;
            if (bCubic && !bWarnedCubic) {
                LOG_WARN(Asset, "{}: clip '{}' uses cubic spline keys; imported as linear through the key values", gltfPath.Filename(), clip.name);
                bWarnedCubic = true;
            }
            channel.interpolation = sampler.interpolation == cgltf_interpolation_type_step ? Assets::AnimationInterpolation::Step : Assets::AnimationInterpolation::Linear;
            channel.node = oldToNew[source.target_node - gltf.nodes];

            const uint32_t keyCount = static_cast<uint32_t>(sampler.input->count);
            const uint32_t components = channel.path == Assets::AnimationPath::Rotation ? 4u : 3u;
            channel.keyCount = keyCount;
            channel.keyOffset = rawSkin.keyTimes.Size();
            rawSkin.keyTimes.Resize(channel.keyOffset + keyCount);
            cgltf_accessor_unpack_floats(sampler.input, rawSkin.keyTimes.Data() + channel.keyOffset, keyCount);

            channel.valueOffset = rawSkin.keyValues.Size();
            rawSkin.keyValues.Resize(channel.valueOffset + keyCount * components);
            for (uint32_t k = 0; k < keyCount; ++k) {
                // Cubic spline keys are in-tangent, value, out-tangent
                const cgltf_size element = bCubic ? k * 3 + 1 : k;
                cgltf_accessor_read_float(sampler.output, element, rawSkin.keyValues.Data() + channel.valueOffset + k * components, components);
            }

            if (keyCount > 0) {
                clip.duration = std::max(clip.duration, rawSkin.keyTimes[channel.keyOffset + keyCount - 1]);
            }
            rawSkin.channels.PushBack(channel);
        }

        clip.channelCount = rawSkin.channels.Size() - clip.channelOffset;
        if (clip.channelCount > 0) {
            rawSkin.clips.PushBack(clip);
        }
    }
}

bool StaticModelGenerateSlot::WriteStaticModel()
{
    ZoneScopedN("WriteStaticModel");

    if (!rawModel.images.IsEmpty()) {
        constexpr uint8_t ROLE_COLOR = 1, ROLE_NORMAL = 2, ROLE_METAL_ROUGH = 4, ROLE_OCCLUSION = 8, ROLE_PACKED = 16;
        auto imageRoles = Core::HeapArray<uint8_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, rawModel.images.Size());
        for (auto& r : imageRoles) {
            r = 0;
        }
        for (const auto& material : rawModel.materials) {
            const auto& idx = material.props.textureImageIndices;
            const auto& idx2 = material.props.textureImageIndices2;
            if (idx.x >= 0) { imageRoles[idx.x] |= ROLE_COLOR; }
            if (idx.w >= 0) { imageRoles[idx.w] |= ROLE_COLOR; }
            if (idx.z >= 0) { imageRoles[idx.z] |= ROLE_NORMAL; }
            if (idx.y >= 0) { imageRoles[idx.y] |= ROLE_METAL_ROUGH; }
            if (idx2.x >= 0) { imageRoles[idx2.x] |= ROLE_OCCLUSION; }
            if (idx2.y >= 0) { imageRoles[idx2.y] |= ROLE_PACKED; }
        }

        // An image shared between roles (ORM: occlusion R + roughness G + metal B) takes the widest format any role needs.
        auto preferredImageFormats = Core::HeapArray<DXGI_FORMAT>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, rawModel.images.Size());
        for (size_t i = 0; i < preferredImageFormats.Size(); ++i) {
            const uint8_t roles = imageRoles[i];
            if (roles & ROLE_COLOR) { preferredImageFormats[i] = DXGI_FORMAT_BC7_UNORM_SRGB; }
            else if (roles == ROLE_NORMAL) { preferredImageFormats[i] = DXGI_FORMAT_BC5_UNORM; }
            else if (roles == ROLE_OCCLUSION) { preferredImageFormats[i] = DXGI_FORMAT_BC4_UNORM; }
            else { preferredImageFormats[i] = DXGI_FORMAT_BC7_UNORM; }
        }


        auto coverageCutoffs = Core::HeapArray<float>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, rawModel.images.Size());
        auto blendUsers = Core::HeapArray<int32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, rawModel.images.Size());
        for (size_t i = 0; i < coverageCutoffs.Size(); ++i) {
            coverageCutoffs[i] = -1.0f;
            blendUsers[i] = -1;
        }
        for (int32_t m = 0; m < static_cast<int32_t>(rawModel.materials.Size()); ++m) {
            const auto& props = rawModel.materials[m].props;
            const int32_t image = props.textureImageIndices.x;
            if (image < 0 || image >= static_cast<int32_t>(coverageCutoffs.Size())) { continue; }
            const auto type = static_cast<Assets::MaterialType>(props.alphaProperties.y);
            if (type == Assets::MaterialType::BLEND) { blendUsers[image] = m; }
            if (type != Assets::MaterialType::CUTOUT) { continue; }
            float& cutoff = coverageCutoffs[image];
            if (cutoff >= 0.0f && cutoff != props.alphaProperties.x) {
                LOG_WARN(Asset, "{}: image {} is cut out at {} and {} by different materials; using the lower", gltfPath.Filename(), image, cutoff, props.alphaProperties.x);
            }
            cutoff = cutoff >= 0.0f ? std::min(cutoff, props.alphaProperties.x) : props.alphaProperties.x;
        }
        for (size_t i = 0; i < coverageCutoffs.Size(); ++i) {
            if (coverageCutoffs[i] >= 0.0f && blendUsers[i] >= 0) {
                LOG_WARN(Asset, "{}: image {} is cut out by one material and blended by material {}; its mips keep the cutout's coverage", gltfPath.Filename(), i, blendUsers[i]);
            }
        }

        auto textureIDs = Core::HeapArray<Assets::TextureID>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, rawModel.images.Size());

        Core::FixedMap<Core::Path, Assets::TextureID> seenTextures(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, rawModel.images.Size());

        const Core::Path texOutDir = textureOutputPath.IsEmpty() ? gltfPath.Parent() / "textures" : textureOutputPath;

        for (int32_t i = 0; i < static_cast<int32_t>(rawModel.images.Size()); ++i) {
            RawImage& image = rawModel.images[i];

            Core::Path textureOutPath;

            if (!image.sourcePath.IsEmpty()) {
                std::string_view relPath = image.sourcePath.View();
                constexpr std::string_view texPrefix = "textures/";
                if (relPath.starts_with(texPrefix)) {
                    relPath = relPath.substr(texPrefix.size());
                }
                constexpr std::string_view extractedPrefix = ".extracted/";
                if (relPath.starts_with(extractedPrefix)) {
                    relPath = relPath.substr(extractedPrefix.size());
                }

                const size_t dotPos = relPath.rfind('.');
                const std::string_view stem = relPath.substr(0, dotPos != std::string_view::npos ? dotPos : relPath.size());
                Core::InlineString<512> texName(stem);
                texName.Append(".wtexture");
                textureOutPath = texOutDir / texName.c_str();
            }
            else {
                char indexBuf[16];
                *std::to_chars(indexBuf, indexBuf + sizeof(indexBuf), i).ptr = '\0';

                Core::InlineString<128> texName(gltfPath.Stem());
                texName.Append("_texture_");
                texName.Append(indexBuf);
                texName.Append(".wtexture");
                textureOutPath = texOutDir / texName.c_str();
            }

            if (const Assets::TextureID* existing = seenTextures.Find(textureOutPath)) {
                textureIDs[i] = *existing;
                continue;
            }
            if (bSkipExistingTextures) {
                // Reuse only current-major textures; stale/missing ones still regenerate so skip mode never wires a dead ID
                if (auto header = Assets::ReadWTextureHeaderAnyVersion(textureOutPath); header && header->major == Assets::TEXTURE_MAJOR_VERSION) {
                    textureIDs[i] = Assets::TextureID{header->textureId};
                    seenTextures.Insert(textureOutPath, textureIDs[i]);
                    continue;
                }
            }
            if (image.data.IsAllocated()) {
                textureIDs[i] = generator->RequestTextureGenerateFromMemory(std::move(image.data), image.w, image.h, image.bpp, textureOutPath, true, preferredImageFormats[i], Assets::TextureCategory::Model,
                                                                            modelId, static_cast<uint32_t>(i), coverageCutoffs[i]);
                seenTextures.Insert(textureOutPath, textureIDs[i]);
            }
            else {
                const Core::Path fullSourcePath = gltfPath.Parent() / image.sourcePath.c_str();
                textureIDs[i] = generator->RequestTextureGenerateFromFile(fullSourcePath, textureOutPath, true, preferredImageFormats[i], false, Assets::TextureCategory::Model,
                                                                          modelId, static_cast<uint32_t>(i), coverageCutoffs[i]);
                seenTextures.Insert(textureOutPath, textureIDs[i]);
            }
        }

        auto texRef = [&](int idx) -> Assets::TextureID {
            return idx >= 0 && idx < static_cast<int>(textureIDs.Size()) ? textureIDs[idx] : Assets::TextureID::INVALID;
        };
        auto sampDesc = [&](int idx) -> Assets::SamplerDesc {
            return idx >= 0 && idx < static_cast<int>(rawModel.samplerInfos.Size()) ? rawModel.samplerInfos[idx] : Assets::SamplerDesc{};
        };

        if (!rawModel.materials.IsEmpty()) {
            for (auto& mat : rawModel.materials) {
                mat.textureRefs[0] = texRef(mat.props.textureImageIndices.x);
                mat.textureRefs[1] = texRef(mat.props.textureImageIndices.y);
                mat.textureRefs[2] = texRef(mat.props.textureImageIndices.z);
                mat.textureRefs[3] = texRef(mat.props.textureImageIndices.w);
                mat.textureRefs[4] = texRef(mat.props.textureImageIndices2.x);
                mat.textureRefs[5] = texRef(mat.props.textureImageIndices2.y);

                mat.samplerDesc[0] = sampDesc(mat.props.textureSamplerIndices.x);
                mat.samplerDesc[1] = sampDesc(mat.props.textureSamplerIndices.y);
                mat.samplerDesc[2] = sampDesc(mat.props.textureSamplerIndices.z);
                mat.samplerDesc[3] = sampDesc(mat.props.textureSamplerIndices.w);
                mat.samplerDesc[4] = sampDesc(mat.props.textureSamplerIndices2.x);
                mat.samplerDesc[5] = sampDesc(mat.props.textureSamplerIndices2.y);

                // Enable anisotropy on detail slots (color, metal/rough, normal)
                for (int32_t s = 0; s < 3; ++s) {
                    if (mat.samplerDesc[s].minFilter == VK_FILTER_LINEAR) {
                        mat.samplerDesc[s].anisotropyEnable = VK_TRUE;
                        mat.samplerDesc[s].maxAnisotropy = 4.0f;
                    }
                }

                // Bindless indices are resolved at load time from textureRefs
                mat.props.textureImageIndices = glm::ivec4(-1);
                mat.props.textureSamplerIndices = glm::ivec4(-1);
                mat.props.textureImageIndices2 = glm::ivec4(-1);
                mat.props.textureSamplerIndices2 = glm::ivec4(-1);
            }
        }
    }
    else {
        if (!rawModel.materials.IsEmpty()) {
            for (auto& mat : rawModel.materials) {
                mat.textureRefs[0] = Assets::TextureID::INVALID;
                mat.textureRefs[1] = Assets::TextureID::INVALID;
                mat.textureRefs[2] = Assets::TextureID::INVALID;
                mat.textureRefs[3] = Assets::TextureID::INVALID;
                mat.textureRefs[4] = Assets::TextureID::INVALID;
                mat.textureRefs[5] = Assets::TextureID::INVALID;
                mat.samplerDesc[0] = Assets::SamplerDesc{};
                mat.samplerDesc[1] = Assets::SamplerDesc{};
                mat.samplerDesc[2] = Assets::SamplerDesc{};
                mat.samplerDesc[3] = Assets::SamplerDesc{};
                mat.samplerDesc[4] = Assets::SamplerDesc{};
                mat.samplerDesc[5] = Assets::SamplerDesc{};
            }
        }
    }


    // Write Output
    {
        ZoneScopedN("WriteStaticModelFile");
        Assets::WStaticModelHeader header{};
        header.modelId = modelId;
        header.contentVersion = contentVersion;
        const size_t copyLen = std::min(rawModel.name.Size(), Assets::WSTATICMODEL_NAME_LENGTH - 1);
        memcpy(header.name, rawModel.name.c_str(), copyLen);
        header.name[copyLen] = '\0';

        uint32_t meshNodeCount = 0;
        for (const auto& node : rawModel.nodes) {
            if (node.meshIndex != ~0u) { ++meshNodeCount; }
        }
        header.nodeCount = static_cast<uint32_t>(rawModel.nodes.Size());
        header.meshNodeCount = meshNodeCount;

        auto body = Core::Vector<std::byte>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, 0);

        header.vertexOffset = static_cast<uint32_t>(body.Size());
        header.vertexCount = static_cast<uint32_t>(rawModel.vertices.Size());
        Assets::WriteVector(body, rawModel.vertices);

        header.indexOffset = static_cast<uint32_t>(body.Size());
        header.indexCount = static_cast<uint32_t>(rawModel.indices.Size());
        Assets::WriteVector(body, rawModel.indices);

        header.meshletVertexOffset = static_cast<uint32_t>(body.Size());
        header.meshletVertexCount = static_cast<uint32_t>(rawModel.meshletVertices.Size());
        Assets::WriteVector(body, rawModel.meshletVertices);

        header.meshletTriangleOffset = static_cast<uint32_t>(body.Size());
        header.meshletTriangleCount = static_cast<uint32_t>(rawModel.meshletTriangles.Size());
        Assets::WriteVector(body, rawModel.meshletTriangles);

        header.meshletOffset = static_cast<uint32_t>(body.Size());
        header.meshletCount = static_cast<uint32_t>(rawModel.meshlets.Size());
        Assets::WriteVector(body, rawModel.meshlets);

        header.primitiveOffset = static_cast<uint32_t>(body.Size());
        header.primitiveCount = static_cast<uint32_t>(rawModel.primitives.Size());
        Assets::WriteArray(body, rawModel.primitives);

        header.materialOffset = static_cast<uint32_t>(body.Size());
        header.materialCount = static_cast<uint32_t>(rawModel.materials.Size());
        for (const auto& mat : rawModel.materials) {
            Assets::WriteMaterial(body, mat);
        }

        header.meshOffset = static_cast<uint32_t>(body.Size());
        header.meshCount = static_cast<uint32_t>(rawModel.allMeshes.Size());
        for (const auto& mesh : rawModel.allMeshes) {
            Assets::WriteMeshInformation(body, mesh);
        }

        Assets::WSkinnedModelHeader skinnedHeader{};
        if (bSkinned) {
            uint32_t widest = 0;
            for (const Assets::SkinVertex& vertex : rawSkin.skinVertices) { widest = std::max(widest, SkinVertexInfluences(vertex)); }
            skinnedHeader.skinInfluences = widest > 4 ? Assets::MAX_SKIN_INFLUENCES : 4;
            skinnedHeader.skinVertexOffset = static_cast<uint32_t>(body.Size());
            for (const Assets::SkinVertex& vertex : rawSkin.skinVertices) {
                Assets::AppendRaw(body, vertex.joints, skinnedHeader.skinInfluences);
                Assets::AppendRaw(body, vertex.weights, skinnedHeader.skinInfluences);
            }
            skinnedHeader.primitiveRangeOffset = static_cast<uint32_t>(body.Size());
            Assets::WriteVector(body, rawSkin.primitiveRanges);
            skinnedHeader.jointOffset = static_cast<uint32_t>(body.Size());
            skinnedHeader.jointCount = static_cast<uint32_t>(rawSkin.joints.Size());
            Assets::WriteArray(body, rawSkin.joints);
            skinnedHeader.clipOffset = static_cast<uint32_t>(body.Size());
            skinnedHeader.clipCount = static_cast<uint32_t>(rawSkin.clips.Size());
            Assets::WriteVector(body, rawSkin.clips);
            skinnedHeader.channelOffset = static_cast<uint32_t>(body.Size());
            skinnedHeader.channelCount = static_cast<uint32_t>(rawSkin.channels.Size());
            Assets::WriteVector(body, rawSkin.channels);
            skinnedHeader.keyTimeOffset = static_cast<uint32_t>(body.Size());
            skinnedHeader.keyTimeCount = static_cast<uint32_t>(rawSkin.keyTimes.Size());
            Assets::WriteVector(body, rawSkin.keyTimes);
            skinnedHeader.keyValueOffset = static_cast<uint32_t>(body.Size());
            skinnedHeader.keyValueCount = static_cast<uint32_t>(rawSkin.keyValues.Size());
            Assets::WriteVector(body, rawSkin.keyValues);
        }

        auto maxCompressedSize = Utils::CompressMaxSize(Assets::DEFAULT_STATIC_MODEL_COMPRESSION, body.Size());
        auto compressedBody = Core::HeapArray<uint8_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, maxCompressedSize);
        size_t realCompressedSize = Utils::Compress(Assets::DEFAULT_STATIC_MODEL_COMPRESSION, body.Data(), body.Size(), compressedBody.Data(), compressedBody.Size());

        header.compressedBodySize = realCompressedSize;
        header.uncompressedBodySize = body.Size();

        auto nodeSection = Core::Vector<std::byte>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, 0);
        for (const auto& node : rawModel.nodes) {
            Assets::WriteNode(nodeSection, node);
        }

        auto headerOut = Core::Vector<std::byte>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, 0);
        if (bSkinned) {
            skinnedHeader.geometry = header;
            Assets::WriteWSkinnedModelHeader(headerOut, skinnedHeader);
        }
        else {
            Assets::WriteWStaticModelHeader(headerOut, header);
        }
        Assets::AppendRaw(nodeSection, &rawModel.modelBounds, sizeof(Assets::ModelBounds));
        if (!Platform::WriteFile(outputPath, headerOut.Data(), headerOut.Size()) ||
            !Platform::AppendFile(outputPath, compressedBody.Data(), realCompressedSize) ||
            !Platform::AppendFile(outputPath, nodeSection.Data(), nodeSection.Size())) {
            LOG_ERROR(Asset, "Failed to write static model file: {}", outputPath.c_str());
            return false;
        }
    }

    progress->value.store(100, std::memory_order_release);
    return true;
}


VkFilter StaticModelGenerateSlot::ExtractFilter(cgltf_filter_type filter)
{
    switch (filter) {
        // nearest samplers
        case cgltf_filter_type_nearest:
        case cgltf_filter_type_nearest_mipmap_nearest:
        case cgltf_filter_type_nearest_mipmap_linear:
            return VK_FILTER_NEAREST;
        // linear samplers
        case cgltf_filter_type_linear:
        case cgltf_filter_type_linear_mipmap_nearest:
        case cgltf_filter_type_linear_mipmap_linear:
        default:
            return VK_FILTER_LINEAR;
    }
}

VkFilter StaticModelGenerateSlot::ExtractMinFilter(cgltf_filter_type filter)
{
    if (filter == cgltf_filter_type_nearest) {
        return VK_FILTER_NEAREST;
    }
    return VK_FILTER_LINEAR;
}

VkSamplerAddressMode StaticModelGenerateSlot::ExtractAddressMode(cgltf_wrap_mode wrap)
{
    switch (wrap) {
        case cgltf_wrap_mode_clamp_to_edge:
            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case cgltf_wrap_mode_mirrored_repeat:
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case cgltf_wrap_mode_repeat:
        default:
            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkSamplerMipmapMode StaticModelGenerateSlot::ExtractMipmapMode(cgltf_filter_type filter)
{
    switch (filter) {
        case cgltf_filter_type_nearest:
        case cgltf_filter_type_nearest_mipmap_nearest:
        case cgltf_filter_type_linear_mipmap_nearest:
            return VK_SAMPLER_MIPMAP_MODE_NEAREST;
        case cgltf_filter_type_linear:
        case cgltf_filter_type_nearest_mipmap_linear:
        case cgltf_filter_type_linear_mipmap_linear:
        default:
            return VK_SAMPLER_MIPMAP_MODE_LINEAR;
    }
}

static const char* SkipJsonSpace(const char* p, const char* end)
{
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) { ++p; }
    return p;
}

static const char* ReadJsonString(const char* p, const char* end, std::string_view& out)
{
    const char* start = ++p;
    while (p < end && *p != '"') { p += *p == '\\' ? 2 : 1; }
    out = {start, static_cast<size_t>(std::min(p, end) - start)};
    return p < end ? p + 1 : end;
}

static const char* SkipJsonValue(const char* p, const char* end)
{
    int32_t depth = 0;
    while (p < end) {
        if (*p == '"') {
            std::string_view unused;
            p = ReadJsonString(p, end, unused);
            continue;
        }
        if (*p == '{' || *p == '[') { ++depth; }
        else if (*p == '}' || *p == ']') {
            if (depth == 0) { return p; }
            --depth;
        }
        else if (*p == ',' && depth == 0) { return p; }
        ++p;
    }
    return p;
}

template<typename Fn>
static void ForEachJsonPair(const char* json, Fn&& fn)
{
    const char* end = json + strlen(json);
    const char* p = SkipJsonSpace(json, end);
    if (p >= end || *p != '{') { return; }
    ++p;
    while (true) {
        p = SkipJsonSpace(p, end);
        if (p >= end || *p != '"') { return; }
        std::string_view key;
        p = SkipJsonSpace(ReadJsonString(p, end, key), end);
        if (p >= end || *p != ':') { return; }
        p = SkipJsonSpace(p + 1, end);
        std::string_view str;
        float numbers[4]{};
        uint32_t count = 0;
        if (p < end && *p == '"') {
            p = ReadJsonString(p, end, str);
        }
        else if (p < end && *p == '[') {
            p = SkipJsonSpace(p + 1, end);
            while (p < end && *p != ']') {
                float v = 0.0f;
                const auto [next, ec] = std::from_chars(p, end, v);
                if (ec != std::errc{}) {
                    p = SkipJsonValue(p, end);
                }
                else {
                    if (count < 4) { numbers[count++] = v; }
                    p = next;
                }
                p = SkipJsonSpace(p, end);
                if (p < end && *p == ',') { p = SkipJsonSpace(p + 1, end); }
            }
            if (p < end) { ++p; }
        }
        else {
            float v = 0.0f;
            const auto [next, ec] = std::from_chars(p, end, v);
            if (ec == std::errc{}) {
                numbers[count++] = v;
                p = next;
            }
            else {
                p = SkipJsonValue(p, end);
            }
        }
        fn(key, str, numbers, count);
        p = SkipJsonSpace(p, end);
        if (p >= end || *p != ',') { return; }
        ++p;
    }
}

static void ApplyMaterialExtras(const cgltf_material& gltfMaterial, Assets::Material& mat, const Assets::MaterialTypeRegistry* types, const Core::Path& gltfPath)
{
    if (gltfMaterial.extras.data == nullptr || types == nullptr) { return; }
    const Assets::MaterialTypeInfo* type = nullptr;
    ForEachJsonPair(gltfMaterial.extras.data, [&](std::string_view key, std::string_view str, const float*, uint32_t) {
        if (key == "materialType") {
            type = types->Find(str);
            if (type == nullptr) { LOG_WARN(Asset, "{}: material '{}' asks for unregistered material type '{}'", gltfPath.Filename(), gltfMaterial.name ? gltfMaterial.name : "", str); }
        }
    });
    if (type == nullptr) { return; }
    Assets::ApplyMaterialType(mat.props, mat.fragmentShader, *type);
    ForEachJsonPair(gltfMaterial.extras.data, [&](std::string_view key, std::string_view, const float* numbers, uint32_t count) {
        if (key == "materialType" || count == 0) { return; }
        if (!Assets::SetMaterialBlobField(*type, mat.props, key, numbers, count)) {
            LOG_WARN(Asset, "{}: material '{}' extra '{}' is not a field of material type {}", gltfPath.Filename(), gltfMaterial.name ? gltfMaterial.name : "", key, type->name.View());
        }
    });
}

MaterialProperties StaticModelGenerateSlot::ExtractMaterial(const cgltf_data& gltf, const cgltf_material& gltfMaterial, int32_t specGlossImageIndex)
{
    MaterialProperties material{};
    material.colorFactor = glm::vec4(1.0f);
    material.metalRoughFactors = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
    material.textureImageIndices = glm::ivec4(-1);
    material.textureSamplerIndices = glm::ivec4(-1);
    material.textureImageIndices2 = glm::ivec4(-1);
    material.textureSamplerIndices2 = glm::ivec4(-1);
    material.colorUvTransform = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    material.metalRoughUvTransform = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    material.normalUvTransform = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    material.emissiveUvTransform = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    material.occlusionUvTransform = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    material.emissiveFactor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    material.alphaProperties = glm::vec4(0.5f, 0.0f, 0.0f, 0.0f);
    material.physicalProperties = glm::vec4(1.5f, 0.0f, 1.0f, 0.0f);

    material.colorFactor = glm::vec4(
        gltfMaterial.pbr_metallic_roughness.base_color_factor[0],
        gltfMaterial.pbr_metallic_roughness.base_color_factor[1],
        gltfMaterial.pbr_metallic_roughness.base_color_factor[2],
        gltfMaterial.pbr_metallic_roughness.base_color_factor[3]);

    material.metalRoughFactors.x = gltfMaterial.pbr_metallic_roughness.metallic_factor;
    material.metalRoughFactors.y = gltfMaterial.pbr_metallic_roughness.roughness_factor;

    if (gltfMaterial.has_pbr_specular_glossiness) {
        const cgltf_pbr_specular_glossiness& sg = gltfMaterial.pbr_specular_glossiness;
        material.colorFactor = glm::vec4(sg.diffuse_factor[0], sg.diffuse_factor[1], sg.diffuse_factor[2], sg.diffuse_factor[3]);
        if (specGlossImageIndex >= 0) {
            material.metalRoughFactors.x = 1.0f;
            material.metalRoughFactors.y = 1.0f;
        }
        else {
            material.metalRoughFactors.x = glm::max(glm::max(sg.specular_factor[0], sg.specular_factor[1]), sg.specular_factor[2]);
            material.metalRoughFactors.y = glm::max(1.0f - sg.glossiness_factor, SPEC_GLOSS_ROUGHNESS_FLOOR);
        }
    }

    material.alphaProperties.x = gltfMaterial.alpha_cutoff;
    material.alphaProperties.z = gltfMaterial.double_sided ? 1.0f : 0.0f;
    material.alphaProperties.w = gltfMaterial.unlit ? 1.0f : 0.0f;

    switch (gltfMaterial.alpha_mode) {
        case cgltf_alpha_mode_opaque:
            material.alphaProperties.y = static_cast<float>(Assets::MaterialType::SOLID);
            break;
        case cgltf_alpha_mode_blend:
            material.alphaProperties.y = static_cast<float>(Assets::MaterialType::BLEND);
            break;
        case cgltf_alpha_mode_mask:
            material.alphaProperties.y = static_cast<float>(Assets::MaterialType::CUTOUT);
            break;
        default:
            break;
    }
    // todo: transparency
    if (gltfMaterial.has_transmission && gltfMaterial.transmission.transmission_factor > 0.0f) {
        material.alphaProperties.y = static_cast<float>(Assets::MaterialType::BLEND);
    }

    material.emissiveFactor = glm::vec4(
        gltfMaterial.emissive_factor[0],
        gltfMaterial.emissive_factor[1],
        gltfMaterial.emissive_factor[2],
        (gltfMaterial.has_emissive_strength ? gltfMaterial.emissive_strength.emissive_strength : 1.0f) * GLTF_EMISSIVE_STRENGTH_TO_NITS);

    material.physicalProperties.x = gltfMaterial.has_ior ? gltfMaterial.ior.ior : 1.5f;
    material.physicalProperties.y = gltfMaterial.has_dispersion ? gltfMaterial.dispersion.dispersion : 0.0f;

    // Handle edge cases for missing samplers/images
    auto fixTextureIndices = [](int& imageIdx, int& samplerIdx) {
        if (imageIdx == -1 && samplerIdx != -1) imageIdx = 0;
        if (samplerIdx == -1 && imageIdx != -1) samplerIdx = 0;
    };

    if (gltfMaterial.pbr_metallic_roughness.base_color_texture.texture != nullptr) {
        LoadTextureIndicesAndUV(gltfMaterial.pbr_metallic_roughness.base_color_texture, gltf, material.textureImageIndices.x, material.textureSamplerIndices.x, material.colorUvTransform);
        fixTextureIndices(material.textureImageIndices.x, material.textureSamplerIndices.x);
    }
    else if (gltfMaterial.has_pbr_specular_glossiness && gltfMaterial.pbr_specular_glossiness.diffuse_texture.texture != nullptr) {
        LoadTextureIndicesAndUV(gltfMaterial.pbr_specular_glossiness.diffuse_texture, gltf, material.textureImageIndices.x, material.textureSamplerIndices.x, material.colorUvTransform);
        fixTextureIndices(material.textureImageIndices.x, material.textureSamplerIndices.x);
    }

    if (gltfMaterial.pbr_metallic_roughness.metallic_roughness_texture.texture != nullptr) {
        LoadTextureIndicesAndUV(gltfMaterial.pbr_metallic_roughness.metallic_roughness_texture, gltf, material.textureImageIndices.y, material.textureSamplerIndices.y, material.metalRoughUvTransform);
        fixTextureIndices(material.textureImageIndices.y, material.textureSamplerIndices.y);
    }
    else if (specGlossImageIndex >= 0) {
        LoadTextureIndicesAndUV(gltfMaterial.pbr_specular_glossiness.specular_glossiness_texture, gltf, material.textureImageIndices.y, material.textureSamplerIndices.y, material.metalRoughUvTransform);
        material.textureImageIndices.y = specGlossImageIndex;
        fixTextureIndices(material.textureImageIndices.y, material.textureSamplerIndices.y);
    }

    if (gltfMaterial.normal_texture.texture != nullptr) {
        LoadTextureIndicesAndUV(gltfMaterial.normal_texture, gltf, material.textureImageIndices.z, material.textureSamplerIndices.z, material.normalUvTransform);
        material.physicalProperties.z = gltfMaterial.normal_texture.scale;
        fixTextureIndices(material.textureImageIndices.z, material.textureSamplerIndices.z);
    }

    if (gltfMaterial.emissive_texture.texture != nullptr) {
        LoadTextureIndicesAndUV(gltfMaterial.emissive_texture, gltf, material.textureImageIndices.w, material.textureSamplerIndices.w, material.emissiveUvTransform);
        fixTextureIndices(material.textureImageIndices.w, material.textureSamplerIndices.w);
    }

    if (gltfMaterial.occlusion_texture.texture != nullptr) {
        LoadTextureIndicesAndUV(gltfMaterial.occlusion_texture, gltf, material.textureImageIndices2.x, material.textureSamplerIndices2.x, material.occlusionUvTransform);
        material.physicalProperties.w = gltfMaterial.occlusion_texture.scale;
        fixTextureIndices(material.textureImageIndices2.x, material.textureSamplerIndices2.x);
    }

    return material;
}

void StaticModelGenerateSlot::LoadTextureIndicesAndUV(const cgltf_texture_view& textureView, const cgltf_data& gltf, int& imageIndex, int& samplerIndex, glm::vec4& uvTransform)
{
    const cgltf_texture& texture = *textureView.texture;

    if (texture.has_basisu && texture.basisu_image != nullptr) {
        imageIndex = static_cast<int>(texture.basisu_image - gltf.images);
    }
    else if (texture.image != nullptr) {
        imageIndex = static_cast<int>(texture.image - gltf.images);
    }

    if (texture.sampler != nullptr) {
        samplerIndex = static_cast<int>(texture.sampler - gltf.samplers);
    }

    if (textureView.has_transform) {
        uvTransform.x = textureView.transform.scale[0];
        uvTransform.y = textureView.transform.scale[1];
        uvTransform.z = textureView.transform.offset[0];
        uvTransform.w = textureView.transform.offset[1];
    }
}

Vec4 StaticModelGenerateSlot::GenerateBoundingSphere(Core::Span<Assets::FullVertex> vertices)
{
    glm::vec3 center = {0, 0, 0};

    for (const auto& vertex : vertices) {
        center += vertex.position;
    }
    center /= static_cast<float>(vertices.Size());


    float radius = glm::dot(vertices[0].position - center, vertices[0].position - center);
    for (size_t i = 1; i < vertices.Size(); ++i) {
        radius = std::max(radius, glm::dot(vertices[i].position - center, vertices[i].position - center));
    }
    radius = std::nextafter(sqrtf(radius), std::numeric_limits<float>::max());

    return {center, radius};
}

void StaticModelGenerateSlot::TopologicalSortNodes(Core::Span<Assets::Node> nodes, Core::Span<uint32_t> oldToNew)
{
    assert(oldToNew.Size() == nodes.Size());

    auto sortedNodes = Core::FixedVector<Assets::Node>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, nodes.Size());
    auto visited = Core::HeapArray<bool>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetGenerator, nodes.Size());
    for (bool& v : visited) {
        v = false;
    }

    // Topological sort
    Core::InlineFunction<void(uint32_t)> visit = [&](uint32_t idx) {
        if (visited[idx]) { return; }
        visited[idx] = true;

        if (nodes[idx].parent != ~0u) {
            visit(nodes[idx].parent);
        }

        oldToNew[idx] = sortedNodes.Size();
        sortedNodes.PushBack(nodes[idx]);
    };

    for (uint32_t i = 0; i < nodes.Size(); ++i) {
        visit(i);
    }

    for (auto& node : sortedNodes) {
        if (node.parent != ~0u) {
            node.parent = oldToNew[node.parent];
        }
    }

    for (int i = 0; i < nodes.Size(); ++i) {
        nodes[i] = sortedNodes[i];
    }
}
} // Render
