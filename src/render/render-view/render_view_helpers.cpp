//
// Created by William on 2026-01-21.
//

#include "render/render-view/render_view_helpers.h"

#include <algorithm>
#include <cmath>

#include "core/containers/arena_fixed_map.h"
#include "core/math/math_helpers.h"
#include "render/interface/render_interface.h"
#include "render/frame_resources.h"
#include "render/pipelines/pipeline_manager.h"
#include "render/types/render_types.h"
#include "render/shaders/shadow_interop.h"

namespace Render
{
static float RadicalInverse(uint32_t index, uint32_t base)
{
    float f = 1.0f;
    float r = 0.0f;
    while (index > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
        index /= base;
    }
    return r;
}

uint32_t ComputeJitterPhaseCount(Render::AntiAliasingMode aaMode, float resolutionScale)
{
    if (aaMode == Render::AntiAliasingMode::FSR2) {
        const float scale = glm::max(resolutionScale, 0.1f);
        return glm::max(1u, static_cast<uint32_t>(std::ceil(8.0f / (scale * scale))));
    }
    return HALTON_SEQUENCE_COUNT;
}

HaltonSample ComputeJitterSample(Render::AntiAliasingMode aaMode, uint64_t frameNumber, uint32_t jitterPhaseCount)
{
    switch (aaMode) {
        case Render::AntiAliasingMode::TAA:
        case Render::AntiAliasingMode::NaiveTAA:
        case Render::AntiAliasingMode::DonutTAA:
            return HALTON_SEQUENCE[(frameNumber + 1) % HALTON_SEQUENCE_COUNT];
        case Render::AntiAliasingMode::SMAAT2X: {
            constexpr HaltonSample SMAA_T2X_OFFSETS[2] = {{-0.25f, -0.25f}, {0.25f, 0.25f}};
            return SMAA_T2X_OFFSETS[frameNumber % 2];
        }
        case Render::AntiAliasingMode::FSR2: {
            // Halton(2,3) from index 1
            const uint32_t index = static_cast<uint32_t>(frameNumber % jitterPhaseCount) + 1u;
            return HaltonSample{RadicalInverse(index, 2) - 0.5f, RadicalInverse(index, 3) - 0.5f};
        }
        default:
            return HaltonSample{0.0f, 0.0f};
    }
}

SceneData GenerateSceneData(const Render::RenderView& view, const Render::AntiAliasingConfiguration& aaConfig, Core::Extent2D renderExtent, uint64_t frameNumber, float deltaTime, float resolutionScale)
{
    const Render::AntiAliasingMode aaMode = aaConfig.mode;
    const glm::mat4 viewMatrix = view.currentViewData.view;
    const glm::mat4 projMatrix = view.currentViewData.proj;

    const glm::mat4 prevViewMatrix = view.previousViewData.view;
    const glm::mat4 prevProjMatrix = view.previousViewData.proj;

    SceneData sceneData{};
    sceneData.view = viewMatrix;
    sceneData.prevView = prevViewMatrix;

    const uint32_t jitterPhaseCount = ComputeJitterPhaseCount(aaMode, resolutionScale);
    const HaltonSample currSample = ComputeJitterSample(aaMode, frameNumber, jitterPhaseCount);
    const HaltonSample prevSample = ComputeJitterSample(aaMode, frameNumber - 1, jitterPhaseCount);

    const float jitterX = currSample.x * 2.0f / static_cast<float>(renderExtent.width);
    const float jitterY = currSample.y * 2.0f / static_cast<float>(renderExtent.height);
    const float prevJitterX = prevSample.x * 2.0f / static_cast<float>(renderExtent.width);
    const float prevJitterY = prevSample.y * 2.0f / static_cast<float>(renderExtent.height);

    glm::mat4 jitteredProj = projMatrix;
    jitteredProj[2][0] += jitterX;
    jitteredProj[2][1] += jitterY;

    glm::mat4 jitteredPrevProj = prevProjMatrix;
    jitteredPrevProj[2][0] += prevJitterX;
    jitteredPrevProj[2][1] += prevJitterY;

    sceneData.jitter = {jitterX, jitterY};
    sceneData.frameIndex = static_cast<uint32_t>(frameNumber);
    sceneData.prevJitter = {prevJitterX, prevJitterY};
    sceneData.proj = jitteredProj;
    sceneData.prevProj = jitteredPrevProj;
    sceneData.uvDerivativeScale = aaMode == Render::AntiAliasingMode::FSR2 ? resolutionScale * std::exp2(aaConfig.fsr2.mipBias) : 1.0f;


    sceneData.viewProj = sceneData.proj * sceneData.view;
    sceneData.prevViewProj = sceneData.prevProj * sceneData.prevView;

    sceneData.invView = glm::inverse(sceneData.view);
    sceneData.invPrevView = glm::inverse(sceneData.prevView);
    sceneData.invProj = glm::inverse(sceneData.proj);
    sceneData.invViewProj = glm::inverse(sceneData.viewProj);

    sceneData.clipToPrevClip = sceneData.prevProj * sceneData.prevView * sceneData.invView * sceneData.invProj;

    sceneData.cameraWorldPos = glm::vec4(view.currentViewData.cameraPos, 1.0f);

    sceneData.texelSize = glm::vec2(1.0f, 1.0f) / glm::vec2(renderExtent.width, renderExtent.height);
    sceneData.mainRenderTargetSize = glm::vec2(renderExtent.width, renderExtent.height);

    sceneData.depthLinearizeMult = -sceneData.proj[3][2];
    sceneData.depthLinearizeAdd = sceneData.proj[2][2];
    if (sceneData.depthLinearizeMult * sceneData.depthLinearizeAdd < 0) {
        sceneData.depthLinearizeAdd = -sceneData.depthLinearizeAdd;
    }
    float tanHalfFOVY = 1.0f / sceneData.proj[1][1];
    float tanHalfFOVX = 1.0F / sceneData.proj[0][0];
    glm::vec2 cameraTanHalfFOV{tanHalfFOVX, tanHalfFOVY};
    sceneData.ndcToViewMul = {cameraTanHalfFOV.x * 2.0f, cameraTanHalfFOV.y * -2.0f};
    sceneData.ndcToViewAdd = {cameraTanHalfFOV.x * -1.0f, cameraTanHalfFOV.y * 1.0f};
    const glm::vec2 texelSize = {1.0f / static_cast<float>(renderExtent.width), 1.0f / static_cast<float>(renderExtent.height)};
    sceneData.ndcToViewMulXPixelSize = {sceneData.ndcToViewMul.x * texelSize.x, sceneData.ndcToViewMul.y * texelSize.y};

    sceneData.frustum = CreateFrustum(sceneData.viewProj);
    sceneData.deltaTime = deltaTime;
    float verticalFOV = view.currentViewData.fovRadians;
    sceneData.lodScreenSizeScale = (static_cast<float>(renderExtent.height) * 0.5f) / tanf(verticalFOV * 0.5f);
    sceneData.clipPlane = {0.0f, 0.0f, 0.0f, 1.0f};

    return sceneData;
}

float ComputeRelaxJitterDelta(Render::AntiAliasingMode aaMode, uint64_t frameNumber, float resolutionScale)
{
    if (aaMode == Render::AntiAliasingMode::TAA || aaMode == Render::AntiAliasingMode::NaiveTAA || aaMode == Render::AntiAliasingMode::DonutTAA || aaMode == Render::AntiAliasingMode::FSR2) {
        const uint32_t jitterPhaseCount = ComputeJitterPhaseCount(aaMode, resolutionScale);
        const HaltonSample curr = ComputeJitterSample(aaMode, frameNumber, jitterPhaseCount);
        const HaltonSample prev = ComputeJitterSample(aaMode, frameNumber - 1, jitterPhaseCount);
        return glm::clamp(glm::max(glm::abs(curr.x - prev.x), glm::abs(curr.y - prev.y)), 0.0f, 1.0f);
    }
    return 0.0f;
}

float ComputeCheckerboardResolveAccumSpeed(Render::AntiAliasingMode aaMode, uint64_t frameNumber, float renderFps, float resolutionScale)
{
    const float jitterDelta = ComputeRelaxJitterDelta(aaMode, frameNumber, resolutionScale);
    const float fps = glm::max(renderFps, 30.0f);
    const float nonLinearAccumSpeed = fps * 0.25f / (1.0f + fps * 0.25f);
    return glm::mix(nonLinearAccumSpeed, 0.5f, jitterDelta);
}

void SanitizeViewFamily(Render::ViewFamily& viewFamily, PipelineManager* pipelineManager, Core::Arena* arena)
{
    // Verify that shading shaders exist. If not use the default error unlit.
    Core::ArenaFixedMap<StringID, bool> pipelineExists{arena, 1024};
    auto checkExists = [&](StringID id) -> bool {
        if (const bool* cached = pipelineExists.Find(id)) { return *cached; }
        bool exists = pipelineManager->GetPipelineEntry(id) != nullptr;
        pipelineExists.Insert(id, exists);
        return exists;
    };

    for (Render::ActiveMaterial& active : viewFamily.renderables.activeMaterials) {
        if (!checkExists(active.material.fragmentShader)) {
            active.material.fragmentShader = "error_unlit"_sid;
        }
    }

    if (viewFamily.settings.lightingShaderOverride) {
        viewFamily.settings.lightingShaderOverride = pipelineManager->ResolveLightingShaderForMode(viewFamily.settings.lightingShaderOverride, viewFamily.settings.lightingMode);
    }
}

void PrepareRenderFamily(Render::ViewFamily& viewFamily)
{
    // Text finalization
    {
        // Sort quads by (fontCurveByteOffset, textMaterialIndex) so each dispatch is wave-uniform on font curve data.
        auto& quads = viewFamily.text.worldGlyphQuads;
        const auto& cpuInsts = viewFamily.text.textInstances;
        std::sort(quads.Data(), quads.Data() + quads.Size(), [&](const WorldGlyphQuad& a, const WorldGlyphQuad& b) {
            const Render::TextInstanceDataFull& ia = cpuInsts[a.drawCallIndex];
            const Render::TextInstanceDataFull& ib = cpuInsts[b.drawCallIndex];
            if (ia.fontCurveByteOffset != ib.fontCurveByteOffset) {
                return ia.fontCurveByteOffset < ib.fontCurveByteOffset;
            }
            return ia.textMaterialIndex < ib.textMaterialIndex;
        });

        auto& drawCalls = viewFamily.text.textDrawCalls;
        if (!quads.IsEmpty()) {
            uint32_t runStart = 0;
            const Render::TextInstanceDataFull* prev = &cpuInsts[quads[0].drawCallIndex];
            for (uint32_t i = 1; i < quads.Size(); ++i) {
                const Render::TextInstanceDataFull& cur = cpuInsts[quads[i].drawCallIndex];
                if (cur.fontCurveByteOffset != prev->fontCurveByteOffset || cur.textMaterialIndex != prev->textMaterialIndex) {
                    drawCalls.PushBack({runStart, i - runStart, prev->fontCurveByteOffset, prev->textMaterialIndex, prev->fontAtlasIndex, prev->sdfGridDims});
                    runStart = i;
                    prev = &cur;
                }
            }
            drawCalls.PushBack({runStart, static_cast<uint32_t>(quads.Size()) - runStart, prev->fontCurveByteOffset, prev->textMaterialIndex, prev->fontAtlasIndex, prev->sdfGridDims});
        }
    }

    // Sprite batch finalization
    {
        auto& sprites = viewFamily.spriteDraws.sprites;
        std::sort(sprites.Data(), sprites.Data() + sprites.Size(), [](const Render::Sprite& a, const Render::Sprite& b) {
            if (a.textureIndex != b.textureIndex) { return a.textureIndex < b.textureIndex; }
            return a.samplerIndex < b.samplerIndex;
        });

        auto& batches = viewFamily.spriteDraws.spriteBatches;
        if (!sprites.IsEmpty()) {
            uint32_t runStart = 0;
            uint32_t prevTex = sprites[0].textureIndex;
            uint32_t prevSampler = sprites[0].samplerIndex;
            for (uint32_t i = 1; i < sprites.Size(); ++i) {
                if (sprites[i].textureIndex != prevTex || sprites[i].samplerIndex != prevSampler) {
                    batches.PushBack({runStart, i - runStart, prevTex, prevSampler});
                    runStart = i;
                    prevTex = sprites[i].textureIndex;
                    prevSampler = sprites[i].samplerIndex;
                }
            }
            batches.PushBack({runStart, static_cast<uint32_t>(sprites.Size()) - runStart, prevTex, prevSampler});
        }
    }
}


static MeshletCullBufferSizes ComputeMeshletCullBufferSizes(size_t elementCapacity, size_t meshletCapacity)
{
    MeshletCullBufferSizes sizes{};
    sizes.instanceMeshletOffsetsBufferSize = elementCapacity * sizeof(InstanceMeshletOffsetPrefixSum);
    const uint32_t level1BlockCount = static_cast<uint32_t>((elementCapacity + INSTANCING_PREFIX_SUM_DISPATCH_X - 1) / INSTANCING_PREFIX_SUM_DISPATCH_X);
    const uint32_t level2BlockCount = (level1BlockCount + INSTANCING_PREFIX_SUM_DISPATCH_X - 1) / INSTANCING_PREFIX_SUM_DISPATCH_X;
    sizes.level1SumsBufferSize = elementCapacity * sizeof(uint32_t);
    sizes.level1BlockSumsBufferSize = level1BlockCount * sizeof(uint32_t);
    sizes.level2SumsBufferSize = level1BlockCount * sizeof(uint32_t);
    sizes.level2BlockSumsBufferSize = level2BlockCount * sizeof(uint32_t);
    sizes.scannedLevel2BlockSumsBufferSize = glm::max(level2BlockCount, INSTANCING_PREFIX_SUM_DISPATCH_X) * sizeof(uint32_t);

    sizes.intermediateMeshletBufferSize = meshletCapacity * sizeof(IntermediateMeshlet);
    const uint32_t meshletLevel1BlockCount = static_cast<uint32_t>((meshletCapacity + INSTANCING_PREFIX_SUM_DISPATCH_X - 1) / INSTANCING_PREFIX_SUM_DISPATCH_X);
    const uint32_t meshletLevel2BlockCount = (meshletLevel1BlockCount + INSTANCING_PREFIX_SUM_DISPATCH_X - 1) / INSTANCING_PREFIX_SUM_DISPATCH_X;
    sizes.meshletLevel1SumsBufferSize = meshletCapacity * sizeof(RegionCounts);
    sizes.meshletLevel1BlockSumsBufferSize = meshletLevel1BlockCount * sizeof(RegionCounts);
    sizes.meshletLevel2SumsBufferSize = meshletLevel1BlockCount * sizeof(RegionCounts);
    sizes.meshletLevel2BlockSumsBufferSize = meshletLevel2BlockCount * sizeof(RegionCounts);
    sizes.meshletScannedLevel2BlockSumsBufferSize = glm::max(meshletLevel2BlockCount, INSTANCING_PREFIX_SUM_DISPATCH_X) * sizeof(RegionCounts);

    sizes.visibleMeshletsBufferSize = meshletCapacity * sizeof(CompactedMeshlet);
    sizes.visibleMeshletUpperBound = static_cast<uint32_t>(meshletCapacity);
    return sizes;
}

SceneBufferSizes ComputeSceneBufferSizes(Render::ViewFamily& viewFamily, ReadbackStruct* readbackData, PipelineManager* _pipelineManager, FrameResourceLimits& _limits)
{
    SceneBufferSizes sizes{};

    _limits.highestModelCount = std::max(_limits.highestModelCount, NextPowerOfTwo(viewFamily.renderables.modelCount));
    _limits.highestLightingCount = std::max(_limits.highestLightingCount, NextPowerOfTwo(_pipelineManager->GetLightingPipelines().Size()));

    uint32_t totalInstanceCountThisFrame = viewFamily.renderables.instanceCount;
    _limits.highestInstanceCount = std::max(_limits.highestInstanceCount, NextPowerOfTwo(totalInstanceCountThisFrame));
    _limits.highestTLASInstanceCount = std::max(_limits.highestTLASInstanceCount, NextPowerOfTwo(totalInstanceCountThisFrame));
    _limits.highestMeshletCount = std::max(_limits.highestMeshletCount, NextPowerOfTwo(readbackData->meshletCount));
    _limits.highestShadowMeshletCount = std::max(_limits.highestShadowMeshletCount, NextPowerOfTwo(readbackData->shadowMeshletCount));
    _limits.highestLocalShadowMeshletCount = std::max(_limits.highestLocalShadowMeshletCount, NextPowerOfTwo(readbackData->localShadowMeshletCount));
    _limits.highestGlyphQuadCount = std::max(_limits.highestGlyphQuadCount, NextPowerOfTwo(viewFamily.text.worldGlyphQuads.Size()));
    _limits.highestUIGlyphQuadCount = std::max(_limits.highestUIGlyphQuadCount, NextPowerOfTwo(viewFamily.ui.uiGlyphQuads.Size()));
    _limits.highestTextInstanceCount = std::max(_limits.highestTextInstanceCount, NextPowerOfTwo(viewFamily.text.textInstances.Size()));
    _limits.highestTextMaterialCount = std::max(_limits.highestTextMaterialCount, NextPowerOfTwo(viewFamily.text.textMaterials.Size()));


    sizes.modelBufferSize = _limits.highestModelCount * sizeof(Model);
    sizes.materialBufferSize = Render::BINDLESS_MATERIAL_BUFFER_SIZE;
    sizes.shadeDispatchBufferSize = Render::BINDLESS_MATERIAL_BUFFER_COUNT * sizeof(BucketDispatchParameters);
    sizes.lightingDispatchBufferSize = _limits.highestLightingCount * sizeof(BucketDispatchParameters);
    sizes.instanceBufferSize = _limits.highestInstanceCount * sizeof(Instance);


    sizes.geometryCull = ComputeMeshletCullBufferSizes(_limits.highestInstanceCount, _limits.highestMeshletCount);
    sizes.shadowCull = ComputeMeshletCullBufferSizes(_limits.highestInstanceCount * CSM_MAX_CASCADES, _limits.highestShadowMeshletCount);
    sizes.localShadowCull = ComputeMeshletCullBufferSizes(_limits.highestInstanceCount * LOCAL_SHADOW_MAX_VIEWS, _limits.highestLocalShadowMeshletCount);

    sizes.glyphQuadBufferSize = _limits.highestGlyphQuadCount * sizeof(WorldGlyphQuad);
    sizes.uiGlyphQuadBufferSize = _limits.highestUIGlyphQuadCount * sizeof(UIGlyphQuad);
    sizes.textInstanceBufferSize = _limits.highestTextInstanceCount * sizeof(TextInstanceData);
    sizes.textMaterialBufferSize = _limits.highestTextMaterialCount * sizeof(TextRenderMaterial);

    return sizes;
}
} // Render
