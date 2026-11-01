//
// Created by William on 2026-04-19.
//

#include "render/post-processing/post_processing.h"

#include <algorithm>
#include <cmath>

#include "render/render_config.h"
#include "render/vulkan/vk_config.h"
#include "render/interface/render_interface.h"
#include "render/render-graph/render_graph.h"
#include "render/render-graph/render_pass.h"
#include "render/passes/final_gather_passes.h"
#include "render/passes/reflection_passes.h"
#include "render/pipelines/pipeline_manager.h"
#include "render/shaders/constants_interop.h"
#include "render/shaders/push_constant_interop.h"
#include "core/containers/inline_string.h"
#include "core/math/constants.h"
#include "render/render_utils.h"

namespace Render
{
static constexpr float EXPOSURE_MIN_LOG_LUMINANCE = -8.0f;
static constexpr float EXPOSURE_MIN_LOG_RANGE = 14.0f;
static constexpr float EXPOSURE_LOG_HEADROOM = 2.0f;

static uint32_t BloomMipCount(uint32_t width)
{
    return (width >= 3840) ? 6u : 5u;
}

/**
 * CAT02 von Kries white balance: maps (temperature, tint) in [-1, 1] to a luminance-normalized linear-sRGB 3x3 gain matrix.
 * Follows the Unity ColorUtils formulation (offset D65 white point in CIE xy, balance in LMS).
 */
static glm::mat3 ComputeWhiteBalanceMatrix(float temperature, float tint)
{
    auto xyToLMS = [](float x, float y) {
        float Y = 1.0f;
        float X = Y * x / y;
        float Z = Y * (1.0f - x - y) / y;
        return glm::vec3(
            0.7328f * X + 0.4296f * Y - 0.1624f * Z,
            -0.7036f * X + 1.6975f * Y + 0.0061f * Z,
            0.0030f * X + 0.0136f * Y + 0.9834f * Z);
    };

    float x = 0.31271f - temperature * (temperature < 0.0f ? 0.1f : 0.05f);
    float standardIlluminantY = 2.87f * x - 3.0f * x * x - 0.27509507f;
    float y = standardIlluminantY + tint * 0.05f;
    glm::vec3 balance = xyToLMS(0.31271f, 0.32902f) / xyToLMS(x, y);

    const glm::mat3 linToLms(
        0.390405f, 0.0708416f, 0.0231082f,
        0.549941f, 0.963172f, 0.128021f,
        0.00892632f, 0.00135775f, 0.936245f);
    const glm::mat3 lmsToLin(
        2.85847f, -0.210182f, -0.0418120f,
        -1.62879f, 1.15820f, -0.118169f,
        -0.0248910f, 0.000324281f, 1.06867f);

    glm::mat3 balanceMat(1.0f);
    balanceMat[0][0] = balance.x;
    balanceMat[1][1] = balance.y;
    balanceMat[2][2] = balance.z;

    glm::mat3 m = lmsToLin * balanceMat * linToLms;
    glm::vec3 white = m * glm::vec3(1.0f);
    float luma = glm::dot(white, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    return m / std::max(luma, 1e-4f);
}

float EV100ToLuminance(float ev100)
{
    return std::exp2(ev100) * 0.125f;
}

float CameraEV100(const Render::PostProcessConfiguration& config)
{
    if (config.exposureMode == Render::ExposureMode::Physical) {
        return std::log2(config.cameraAperture * config.cameraAperture * config.cameraShutterInv * 100.0f / config.cameraISO);
    }
    return config.exposureManualEV100;
}

static void ReadbackAdaptedLuminance(RenderGraph& graph, const SceneResources& scene)
{
    if (!scene.readback.IsValid()) { return; }
    auto& readbackPass = graph.AddPass("[Exposure] Readback Adapted Luminance"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::PostProcessing);
    readbackPass.ReadTransferBuffer(scene.luminance);
    readbackPass.WriteTransferBuffer(scene.readback);
    readbackPass.Execute([&scene](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        const VkBufferCopy copy{0, offsetof(ReadbackStruct, adaptedLuminance), sizeof(float)};
        vkCmdCopyBuffer(cmd, graph.GetBufferHandle(scene.luminance), graph.GetBufferHandle(scene.readback), 1, &copy);
    });
}

RDGTexture PPExposure(PostProcessContext& ctx, RDGTexture input)
{
    RenderGraph& graph = ctx.graph;
    PipelineManager* pipelines = ctx.pipelines;
    const Render::PostProcessConfiguration& config = ctx.config;
    const SceneResources& scene = ctx.scene;
    float deltaTime = ctx.deltaTime;

    if (config.exposureMode != Render::ExposureMode::Auto) {
        auto& cameraPass = graph.AddPass("[Exposure] Camera Luminance"_sid, VK_PIPELINE_STAGE_2_CLEAR_BIT, Render::RenderCategory::PostProcessing);
        cameraPass.WriteTransferBuffer(scene.luminance);
        cameraPass.Execute([&scene, luminance = EV100ToLuminance(CameraEV100(config))](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
            vkCmdUpdateBuffer(cmd, graph.GetBufferHandle(scene.luminance), 0, sizeof(float), &luminance);
        });
        ReadbackAdaptedLuminance(graph, scene);
        return input;
    }

    // Overlays (text/sprites/debug lines) composite pre-AA into the chain input
    const bool bPreOverlay = ctx.targets.preOverlayColor.IsValid();
    const RDGTexture meteringSource = bPreOverlay ? ctx.targets.preOverlayColor : input;
    const uint32_t width = bPreOverlay ? ctx.preAaExtent.width : ctx.extent.width;
    const uint32_t height = bPreOverlay ? ctx.preAaExtent.height : ctx.extent.height;

    const RDGBuffer histogram = graph.CreateBuffer("luminance_histogram"_sid, POST_PROCESS_LUMINANCE_BUFFER_SIZE, false);

    // The persistent luminance buffer is declared by the frame setup; a first life still needs its seed.
    const bool bInitLuminance = !graph.ResourceHasVersion("luminance_buffer"_sid, 0);
    if (bInitLuminance) {
        auto& initPass = graph.AddPass("[Exposure] Init Luminance"_sid, VK_PIPELINE_STAGE_2_CLEAR_BIT, Render::RenderCategory::PostProcessing);
        initPass.WriteTransferBuffer(scene.luminance);
        initPass.Execute([&scene, target = config.exposureTargetLuminance](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
            vkCmdUpdateBuffer(cmd, graph.GetBufferHandle(scene.luminance), 0, sizeof(float), &target);
        });
    }

    auto& clearPass = graph.AddPass("[Exposure] Clear Histogram"_sid, VK_PIPELINE_STAGE_2_CLEAR_BIT, Render::RenderCategory::PostProcessing);
    clearPass.WriteTransferBuffer(histogram);
    clearPass.Execute([histogram](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        vkCmdFillBuffer(cmd, graph.GetBufferHandle(histogram), 0, VK_WHOLE_SIZE, 0);
    });

    // Meters every other pixel per axis with a per-frame 2x2 phase; statistics are insensitive to the decimation
    const uint32_t gridWidth = (width + 1) / 2;
    const uint32_t gridHeight = (height + 1) / 2;
    const uint32_t phase = static_cast<uint32_t>(ctx.frameNumber) & 3u;

    const float logLuminanceRange = std::max(EXPOSURE_MIN_LOG_RANGE, std::log2(EV100ToLuminance(config.exposureMaxEV100)) + EXPOSURE_LOG_HEADROOM - EXPOSURE_MIN_LOG_LUMINANCE);

    auto& histogramPass = graph.AddPass("[Exposure] Build Histogram"_sid, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    histogramPass.ReadSampledImage(meteringSource);
    histogramPass.ReadWriteBuffer(histogram);
    histogramPass.Execute([width, height, gridWidth, gridHeight, phase, meteringSource, histogram, pipelines, logLuminanceRange, preExposure = ctx.preExposure](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        HistogramBuildPushConstant pc{
            .hdrImageIndex = graph.GetSampledImageViewDescriptorIndex(meteringSource),
            .preExposure = preExposure,
            .histogramBufferAddress = graph.GetBufferAddress(histogram),
            .width = width,
            .height = height,
            .minLogLuminance = EXPOSURE_MIN_LOG_LUMINANCE,
            .oneOverLogLuminanceRange = 1.0f / logLuminanceRange,
            .sampleOffset = {phase & 1u, phase >> 1u},
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("exposure_build_histogram"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (gridWidth + POST_PROCESS_LUMINANCE_DISPATCH_X - 1) / POST_PROCESS_LUMINANCE_DISPATCH_X;
        uint32_t yDispatch = (gridHeight + POST_PROCESS_LUMINANCE_DISPATCH_Y - 1) / POST_PROCESS_LUMINANCE_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    const float lowPercentile = std::clamp(config.exposureLowPercentile, 0.0f, 0.95f);
    const float highPercentile = std::clamp(config.exposureHighPercentile, lowPercentile + 0.01f, 1.0f);
    const float alphaBrighten = 1.0f - std::exp2(-config.exposureSpeedBrighten * deltaTime);
    const float alphaDarken = 1.0f - std::exp2(-config.exposureSpeedDarken * deltaTime);
    const float minAdaptedLuminance = EV100ToLuminance(config.exposureMinEV100);
    const float maxAdaptedLuminance = std::max(minAdaptedLuminance, EV100ToLuminance(config.exposureMaxEV100));

    auto& exposurePass = graph.AddPass("[Exposure] Calculate Exposure"_sid, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    exposurePass.ReadBuffer(histogram);
    exposurePass.ReadWriteBuffer(scene.luminance);
    exposurePass.Execute([&scene, histogram, gridWidth, gridHeight, pipelines, logLuminanceRange, lowPercentile, highPercentile, alphaBrighten, alphaDarken, minAdaptedLuminance, maxAdaptedLuminance](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        ExposureCalculatePushConstant pc{
            .histogramBufferAddress = graph.GetBufferAddress(histogram),
            .luminanceBufferAddress = graph.GetBufferAddress(scene.luminance),
            .minLogLuminance = EXPOSURE_MIN_LOG_LUMINANCE,
            .logLuminanceRange = logLuminanceRange,
            .alphaBrighten = alphaBrighten,
            .alphaDarken = alphaDarken,
            .lowPercentile = lowPercentile,
            .highPercentile = highPercentile,
            .minAdaptedLuminance = minAdaptedLuminance,
            .maxAdaptedLuminance = maxAdaptedLuminance,
            .totalPixels = gridWidth * gridHeight,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("exposure_calculate_average"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, 1, 1, 1);
    });

    ReadbackAdaptedLuminance(graph, scene);

    return input;
}

RDGTexture PPDepthOfField(RenderGraph& graph, PipelineManager* pipelines, const Render::PostProcessConfiguration& config, const RenderTargets& targets, const SceneResources& scene, Core::Extent2D extent,
                          uint64_t frameNumber, RDGTexture input)
{
    if (!config.bDepthOfFieldEnabled) { return input; }
    const uint32_t width = extent.width;
    const uint32_t height = extent.height;
    const uint32_t renderWidth = extent.width;
    const uint32_t renderHeight = extent.height;
    RDGTexture depthStencil = targets.depthCopy;

    const uint32_t halfWidth = std::max(1u, (width + 1) / 2);
    const uint32_t halfHeight = std::max(1u, (height + 1) / 2);
    const float nearRadiusPx = std::max(0.0f, config.dofNearRadiusPx);
    const float farRadiusPx = std::max(0.0f, config.dofFarRadiusPx);
    const float sharpHalfRange = std::max(0.0f, config.dofFocusRange) * 0.5f;
    const float nearTransitionInv = 1.0f / std::max(0.01f, config.dofNearTransition);
    const float farTransitionInv = 1.0f / std::max(0.01f, config.dofFarTransition);

    const RDGTexture colorCoc = graph.CreateTexture("dof_color_coc"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, halfWidth, halfHeight, 1}, std::nullopt, true);
    const RDGTexture cocFarMin = graph.CreateTexture("dof_coc_far_min"_sid, TextureInfo{VK_FORMAT_R16_SFLOAT, halfWidth, halfHeight, 1}, std::nullopt, true);

    RenderPass& cocPass = graph.AddPass("[DoF] CoC Downsample"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    cocPass.ReadBuffer(scene.sceneData);
    cocPass.ReadSampledImage(input);
    cocPass.ReadSampledImage(depthStencil);
    cocPass.WriteStorageImage(colorCoc);
    cocPass.WriteStorageImage(cocFarMin);
    cocPass.Execute([&scene, width, height, renderWidth, renderHeight, halfWidth, halfHeight, input, depthStencil, colorCoc, cocFarMin, pipelines, nearRadiusPx, farRadiusPx, sharpHalfRange, nearTransitionInv, farTransitionInv, focusDistance = config.dofFocusDistance](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        DofCocPushConstant pc{
            .sceneData = graph.GetBufferAddress(scene.sceneData),
            .outputExtent = {halfWidth, halfHeight},
            .inputExtent = {width, height},
            .renderExtent = {renderWidth, renderHeight},
            .sceneColorIndex = graph.GetSampledImageViewDescriptorIndex(input),
            .depthIndex = graph.GetSampledImageViewDescriptorIndex(depthStencil),
            .outputIndex = graph.GetStorageImageViewDescriptorIndex(colorCoc),
            .farMinIndex = graph.GetStorageImageViewDescriptorIndex(cocFarMin),
            .focusDistance = focusDistance,
            .sharpHalfRange = sharpHalfRange,
            .nearTransitionInv = nearTransitionInv,
            .farTransitionInv = farTransitionInv,
            .nearRadiusPx = nearRadiusPx,
            .farRadiusPx = farRadiusPx,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_coc"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (halfWidth + POST_PROCESS_DOF_DISPATCH_X - 1) / POST_PROCESS_DOF_DISPATCH_X;
        uint32_t yDispatch = (halfHeight + POST_PROCESS_DOF_DISPATCH_Y - 1) / POST_PROCESS_DOF_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    const uint32_t mip1Width = std::max(1u, (halfWidth + 1) / 2);
    const uint32_t mip1Height = std::max(1u, (halfHeight + 1) / 2);
    const uint32_t mip2Width = std::max(1u, (mip1Width + 1) / 2);
    const uint32_t mip2Height = std::max(1u, (mip1Height + 1) / 2);

    const RDGTexture colorCocMip1 = graph.CreateTexture("dof_color_coc_mip1"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, mip1Width, mip1Height, 1}, std::nullopt, true);
    const RDGTexture colorCocMip2 = graph.CreateTexture("dof_color_coc_mip2"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, mip2Width, mip2Height, 1}, std::nullopt, true);

    struct MipStep { StringID passName; RDGTexture input; RDGTexture output; uint32_t inW, inH, outW, outH; };
    const MipStep mipSteps[2] = {
        {"[DoF] Color Mip 1"_sid, colorCoc, colorCocMip1, halfWidth, halfHeight, mip1Width, mip1Height},
        {"[DoF] Color Mip 2"_sid, colorCocMip1, colorCocMip2, mip1Width, mip1Height, mip2Width, mip2Height},
    };
    for (const MipStep& step : mipSteps) {
        RenderPass& mipPass = graph.AddPass(step.passName, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
        mipPass.ReadSampledImage(step.input);
        mipPass.WriteStorageImage(step.output);
        mipPass.Execute([step, pipelines](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
            DofMipPushConstant pc{
                .inputExtent = {step.inW, step.inH},
                .outputExtent = {step.outW, step.outH},
                .inputIndex = graph.GetSampledImageViewDescriptorIndex(step.input),
                .outputIndex = graph.GetStorageImageViewDescriptorIndex(step.output),
            };

            const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_mip"_sid);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
            vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            uint32_t xDispatch = (step.outW + POST_PROCESS_DOF_DISPATCH_X - 1) / POST_PROCESS_DOF_DISPATCH_X;
            uint32_t yDispatch = (step.outH + POST_PROCESS_DOF_DISPATCH_Y - 1) / POST_PROCESS_DOF_DISPATCH_Y;
            vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
        });
    }

    const uint32_t tiledX = (halfWidth + POST_PROCESS_DOF_TILE_SIZE - 1) / POST_PROCESS_DOF_TILE_SIZE;
    const uint32_t tiledY = (halfHeight + POST_PROCESS_DOF_TILE_SIZE - 1) / POST_PROCESS_DOF_TILE_SIZE;
    const float maxRadiusHalfResPx = std::max(nearRadiusPx, farRadiusPx) * 0.5f;
    const uint32_t dilationRadius = static_cast<uint32_t>(std::ceil(maxRadiusHalfResPx / static_cast<float>(POST_PROCESS_DOF_TILE_SIZE)));

    const RDGTexture tiledMax = graph.CreateTexture("dof_tiled_max"_sid, TextureInfo{VK_FORMAT_R16G16_SFLOAT, tiledX, tiledY, 1}, std::nullopt, true);
    const RDGTexture tiledNeighborMax = graph.CreateTexture("dof_tiled_neighbor_max"_sid, TextureInfo{VK_FORMAT_R16G16_SFLOAT, tiledX, tiledY, 1}, std::nullopt, true);
    const RDGBuffer dispatchArgs = graph.CreateBuffer("dof_dispatch_args"_sid, 3 * sizeof(uint32_t), false);
    const RDGBuffer tileList = graph.CreateBuffer("dof_tile_list"_sid, tiledX * tiledY * sizeof(uint32_t), false);

    RenderPass& argsInitPass = graph.AddPass("[DoF] Args Init"_sid, VK_PIPELINE_STAGE_2_CLEAR_BIT, Render::RenderCategory::PostProcessing);
    argsInitPass.WriteTransferBuffer(dispatchArgs);
    argsInitPass.Execute([dispatchArgs](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        const uint32_t init[3] = {0u, 1u, 1u};
        vkCmdUpdateBuffer(cmd, graph.GetBufferHandle(dispatchArgs), 0, sizeof(init), init);
    });

    RenderPass& tileMaxPass = graph.AddPass("[DoF] Tile Max"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    tileMaxPass.ReadSampledImage(colorCoc);
    tileMaxPass.WriteStorageImage(tiledMax);
    tileMaxPass.Execute([halfWidth, halfHeight, tiledX, tiledY, pipelines, colorCoc, tiledMax](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        DofTileMaxPushConstant pc{
            .sourceExtent = {halfWidth, halfHeight},
            .tileExtent = {tiledX, tiledY},
            .cocIndex = graph.GetSampledImageViewDescriptorIndex(colorCoc),
            .tileMaxIndex = graph.GetStorageImageViewDescriptorIndex(tiledMax),
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_tile_max"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, tiledX, tiledY, 1);
    });

    RenderPass& neighborMaxPass = graph.AddPass("[DoF] Neighbor Max"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    neighborMaxPass.ReadSampledImage(tiledMax);
    neighborMaxPass.WriteStorageImage(tiledNeighborMax);
    neighborMaxPass.ReadWriteBuffer(dispatchArgs);
    neighborMaxPass.ReadWriteBuffer(tileList);
    neighborMaxPass.Execute([tiledX, tiledY, pipelines, dilationRadius, tiledMax, tiledNeighborMax, dispatchArgs, tileList](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        DofNeighborMaxPushConstant pc{
            .tileExtent = {tiledX, tiledY},
            .tileMaxIndex = graph.GetSampledImageViewDescriptorIndex(tiledMax),
            .neighborMaxIndex = graph.GetStorageImageViewDescriptorIndex(tiledNeighborMax),
            .dilationRadius = dilationRadius,
            .tileListBuffer = graph.GetBufferAddress(tileList),
            .indirectArgsBuffer = graph.GetBufferAddress(dispatchArgs),
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_neighbor_max"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (tiledX + POST_PROCESS_DOF_NEIGHBOR_DISPATCH_X - 1) / POST_PROCESS_DOF_NEIGHBOR_DISPATCH_X;
        uint32_t yDispatch = (tiledY + POST_PROCESS_DOF_NEIGHBOR_DISPATCH_Y - 1) / POST_PROCESS_DOF_NEIGHBOR_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    const RDGTexture dofNear = graph.CreateTexture("dof_near"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, halfWidth, halfHeight, 1}, std::nullopt, true);
    const RDGTexture dofFar = graph.CreateTexture("dof_far"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, halfWidth, halfHeight, 1}, std::nullopt, true);

    // Unlisted tiles are never gathered; alpha 0 is what tells the composite to keep the sharp pixel
    RenderPass& layerClearPass = graph.AddPass("[DoF] Layer Clear"_sid, VK_PIPELINE_STAGE_2_CLEAR_BIT, Render::RenderCategory::PostProcessing);
    layerClearPass.WriteClearImage(dofNear);
    layerClearPass.WriteClearImage(dofFar);
    layerClearPass.Execute([dofNear, dofFar](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        VkClearColorValue clearValue{};
        VkImageSubresourceRange range{};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.levelCount = 1;
        range.layerCount = 1;
        vkCmdClearColorImage(cmd, graph.GetImageHandle(dofNear), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clearValue, 1, &range);
        vkCmdClearColorImage(cmd, graph.GetImageHandle(dofFar), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clearValue, 1, &range);
    });

    RenderPass& gatherPass = graph.AddPass("[DoF] Gather"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    gatherPass.ReadSampledImage(colorCoc);
    gatherPass.ReadSampledImage(colorCocMip1);
    gatherPass.ReadSampledImage(colorCocMip2);
    gatherPass.ReadSampledImage(tiledNeighborMax);
    gatherPass.ReadIndirectBuffer(dispatchArgs);
    gatherPass.ReadBuffer(tileList);
    gatherPass.WriteStorageImage(dofNear);
    gatherPass.WriteStorageImage(dofFar);
    gatherPass.Execute([halfWidth, halfHeight, pipelines, frameIndex = static_cast<uint32_t>(frameNumber), colorCoc, colorCocMip1, colorCocMip2, tiledNeighborMax, dispatchArgs, tileList, dofNear,
            dofFar](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        DofGatherPushConstant pc{
            .tileListBuffer = graph.GetBufferAddress(tileList),
            .sourceExtent = {halfWidth, halfHeight},
            .cocIndex = graph.GetSampledImageViewDescriptorIndex(colorCoc),
            .mip1Index = graph.GetSampledImageViewDescriptorIndex(colorCocMip1),
            .mip2Index = graph.GetSampledImageViewDescriptorIndex(colorCocMip2),
            .tileNeighborMaxIndex = graph.GetSampledImageViewDescriptorIndex(tiledNeighborMax),
            .nearOutputIndex = graph.GetStorageImageViewDescriptorIndex(dofNear),
            .farOutputIndex = graph.GetStorageImageViewDescriptorIndex(dofFar),
            .frameIndex = frameIndex,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_gather"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatchIndirect(cmd, graph.GetBufferHandle(dispatchArgs), 0);
    });

    const RDGTexture nearFiltered = graph.CreateTexture("dof_near_filtered"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, halfWidth, halfHeight, 1}, std::nullopt, true);
    const RDGTexture farFiltered = graph.CreateTexture("dof_far_filtered"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, halfWidth, halfHeight, 1}, std::nullopt, true);

    RenderPass& layerBlurPass = graph.AddPass("[DoF] Layer Blur"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    layerBlurPass.ReadSampledImage(colorCoc);
    layerBlurPass.ReadSampledImage(dofNear);
    layerBlurPass.ReadSampledImage(dofFar);
    layerBlurPass.WriteStorageImage(nearFiltered);
    layerBlurPass.WriteStorageImage(farFiltered);
    layerBlurPass.Execute([halfWidth, halfHeight, pipelines, colorCoc, dofNear, dofFar, nearFiltered, farFiltered](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        DofLayerBlurPushConstant pc{
            .extent = {halfWidth, halfHeight},
            .cocIndex = graph.GetSampledImageViewDescriptorIndex(colorCoc),
            .nearIndex = graph.GetSampledImageViewDescriptorIndex(dofNear),
            .farIndex = graph.GetSampledImageViewDescriptorIndex(dofFar),
            .nearOutputIndex = graph.GetStorageImageViewDescriptorIndex(nearFiltered),
            .farOutputIndex = graph.GetStorageImageViewDescriptorIndex(farFiltered),
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_layer_blur"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (halfWidth + POST_PROCESS_DOF_DISPATCH_X - 1) / POST_PROCESS_DOF_DISPATCH_X;
        uint32_t yDispatch = (halfHeight + POST_PROCESS_DOF_DISPATCH_Y - 1) / POST_PROCESS_DOF_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    const RDGTexture dofOutput = graph.CreateTexture("dof_output"_sid, TextureInfo{COLOR_ATTACHMENT_FORMAT, width, height, 1}, std::nullopt, true);

    RenderPass& compositePass = graph.AddPass("[DoF] Composite"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    compositePass.ReadSampledImage(input);
    compositePass.ReadSampledImage(cocFarMin);
    compositePass.ReadSampledImage(nearFiltered);
    compositePass.ReadSampledImage(farFiltered);
    compositePass.WriteStorageImage(dofOutput);
    compositePass.Execute([width, height, input, pipelines, cocFarMin, nearFiltered, farFiltered, dofOutput](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        DofCompositePushConstant pc{
            .extent = {width, height},
            .sceneColorIndex = graph.GetSampledImageViewDescriptorIndex(input),
            .farMinCocIndex = graph.GetSampledImageViewDescriptorIndex(cocFarMin),
            .nearIndex = graph.GetSampledImageViewDescriptorIndex(nearFiltered),
            .farIndex = graph.GetSampledImageViewDescriptorIndex(farFiltered),
            .outputIndex = graph.GetStorageImageViewDescriptorIndex(dofOutput),
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("dof_composite"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (width + POST_PROCESS_DOF_DISPATCH_X - 1) / POST_PROCESS_DOF_DISPATCH_X;
        uint32_t yDispatch = (height + POST_PROCESS_DOF_DISPATCH_Y - 1) / POST_PROCESS_DOF_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    return dofOutput;
}

RDGTexture PPMotionBlur(PostProcessContext& ctx, RDGTexture input)
{
    if (!ctx.config.bMotionBlurEnabled) { return input; }
    const RDGTexture objectMotion = ctx.targets.objectMotion;
    if (!objectMotion.IsValid()) { return input; }
    RenderGraph& graph = ctx.graph;
    const SceneResources& scene = ctx.scene;
    const uint32_t width = ctx.extent.width;
    const uint32_t height = ctx.extent.height;
    const uint32_t renderWidth = ctx.preAaExtent.width;
    const uint32_t renderHeight = ctx.preAaExtent.height;
    PipelineManager* pipelines = ctx.pipelines;
    RDGTexture velocity = ctx.targets.gbufferOne;
    RDGTexture depthStencil = ctx.targets.depthCopy;
    float depthScale = ctx.config.motionBlurDepthScale;

    float velocityScale = ctx.config.motionBlurVelocityScale;
    if (ctx.config.motionBlurTargetFps > 0.0f && ctx.deltaTime > DIVISION_EPSILON) {
        velocityScale /= ctx.deltaTime * ctx.config.motionBlurTargetFps;
    }
    velocityScale *= 0.5f;

    const float maxRadiusPx = std::max(1.0f, ctx.config.motionBlurMaxRadiusPx);
    const uint32_t dilationRadius = static_cast<uint32_t>(std::ceil(maxRadiusPx / static_cast<float>(POST_PROCESS_MOTION_BLUR_TILE_SIZE)));

    const float objectScale = ctx.config.motionBlurObjectScale;
    const float cameraRotationScale = ctx.config.motionBlurCameraRotationScale;
    const float cameraTranslationScale = ctx.config.motionBlurCameraTranslationScale;
    const float cameraDeadZonePx = ctx.config.motionBlurCameraDeadZonePx;
    const float cameraMaxRadiusPx = std::min(ctx.config.motionBlurCameraMaxRadiusPx, maxRadiusPx);

    const RDGTexture extractedVelocity = graph.CreateTexture("motion_blur_velocity"_sid, TextureInfo{VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 1}, std::nullopt, true);
    RenderPass& velocityExtractPass = graph.AddPass("[Motion Blur] Velocity Extract"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    velocityExtractPass.ReadBuffer(scene.sceneData);
    velocityExtractPass.ReadSampledImage(objectMotion);
    velocityExtractPass.ReadSampledImage(velocity);
    velocityExtractPass.ReadSampledImage(depthStencil);
    const RDGTexture virtualMotion = ctx.targets.reflectionVirtualMotion;
    const bool bVirtualMotion = virtualMotion.IsValid();
    if (bVirtualMotion) {
        velocityExtractPass.ReadSampledImage(virtualMotion);
    }
    velocityExtractPass.WriteStorageImage(extractedVelocity);
    velocityExtractPass.Execute([&scene, width, height, renderWidth, renderHeight, pipelines, velocity, depthStencil, velocityScale, objectScale, cameraRotationScale, cameraTranslationScale,
                                 cameraDeadZonePx, cameraMaxRadiusPx, bVirtualMotion, objectMotion, virtualMotion, extractedVelocity](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        MotionBlurVelocityExtractPushConstant pc{
            .sceneData = graph.GetBufferAddress(scene.sceneData),
            .extent = {width, height},
            .renderExtent = {renderWidth, renderHeight},
            .gbufferOneIndex = graph.GetSampledImageViewDescriptorIndex(velocity),
            .depthBufferIndex = graph.GetSampledImageViewDescriptorIndex(depthStencil),
            .objectMotionIndex = graph.GetSampledImageViewDescriptorIndex(objectMotion),
            .outputIndex = graph.GetStorageImageViewDescriptorIndex(extractedVelocity),
            .objectScale = objectScale,
            .cameraRotationScale = cameraRotationScale,
            .cameraTranslationScale = cameraTranslationScale,
            .cameraDeadZonePx = cameraDeadZonePx,
            .cameraMaxRadiusPx = cameraMaxRadiusPx,
            .velocityScale = velocityScale,
            .virtualMotionIndex = bVirtualMotion ? graph.GetSampledImageViewDescriptorIndex(virtualMotion) : ~0u,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("motion_blur_velocity_extract"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (width + POST_PROCESS_MOTION_BLUR_DISPATCH_X - 1) / POST_PROCESS_MOTION_BLUR_DISPATCH_X;
        uint32_t yDispatch = (height + POST_PROCESS_MOTION_BLUR_DISPATCH_Y - 1) / POST_PROCESS_MOTION_BLUR_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });
    velocity = extractedVelocity;

    uint32_t blurTiledX = (width + POST_PROCESS_MOTION_BLUR_TILE_SIZE - 1) / POST_PROCESS_MOTION_BLUR_TILE_SIZE;
    uint32_t blurTiledY = (height + POST_PROCESS_MOTION_BLUR_TILE_SIZE - 1) / POST_PROCESS_MOTION_BLUR_TILE_SIZE;
    const RDGTexture tiledMax = graph.CreateTexture("motion_blur_tiled_max"_sid, TextureInfo{VK_FORMAT_R16G16_SFLOAT, blurTiledX, blurTiledY, 1}, std::nullopt, true);
    const RDGTexture tiledNeighborMax = graph.CreateTexture("motion_blur_tiled_neighbor_max"_sid, TextureInfo{VK_FORMAT_R16G16_SFLOAT, blurTiledX, blurTiledY, 1}, std::nullopt, true);
    const RDGTexture blurOutput = graph.CreateTexture("motion_blur_output"_sid, TextureInfo{COLOR_ATTACHMENT_FORMAT, width, height, 1}, std::nullopt, true);
    const RDGBuffer dispatchArgs = graph.CreateBuffer("motion_blur_dispatch_args"_sid, 3 * sizeof(uint32_t), false);
    const RDGBuffer tileList = graph.CreateBuffer("motion_blur_tile_list"_sid, blurTiledX * blurTiledY * sizeof(uint32_t), false);

    RenderPass& argsInitPass = graph.AddPass("[Motion Blur] Args Init"_sid, VK_PIPELINE_STAGE_2_CLEAR_BIT, Render::RenderCategory::PostProcessing);
    argsInitPass.WriteTransferBuffer(dispatchArgs);
    argsInitPass.Execute([dispatchArgs](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        const uint32_t init[3] = {0u, 1u, 1u};
        vkCmdUpdateBuffer(cmd, graph.GetBufferHandle(dispatchArgs), 0, sizeof(init), init);
    });

    RenderPass& motionBlurTiledMaxPass = graph.AddPass("[Motion Blur] Tiled Max"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    motionBlurTiledMaxPass.ReadSampledImage(velocity);
    motionBlurTiledMaxPass.WriteStorageImage(tiledMax);
    motionBlurTiledMaxPass.Execute([width, height, blurTiledX, blurTiledY, pipelines, velocity, tiledMax, velocityScale, maxRadiusPx](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        MotionBlurTileVelocityPushConstant pc{
            .velocityBufferSize = {width, height},
            .tileBufferSize = {blurTiledX, blurTiledY},
            .velocityBufferIndex = graph.GetSampledImageViewDescriptorIndex(velocity),
            .tileMaxIndex = graph.GetStorageImageViewDescriptorIndex(tiledMax),
            .velocityScale = velocityScale,
            .maxRadiusPx = maxRadiusPx,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("motion_blur_tile_max"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, blurTiledX, blurTiledY, 1);
    });

    RenderPass& motionBlurNeighborMax = graph.AddPass("[Motion Blur] Neighbor Max"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    motionBlurNeighborMax.ReadSampledImage(tiledMax);
    motionBlurNeighborMax.WriteStorageImage(tiledNeighborMax);
    motionBlurNeighborMax.ReadWriteBuffer(dispatchArgs);
    motionBlurNeighborMax.ReadWriteBuffer(tileList);
    motionBlurNeighborMax.Execute([width, height, blurTiledX, blurTiledY, pipelines, dilationRadius, tiledMax, tiledNeighborMax, dispatchArgs, tileList](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        MotionBlurNeighborMaxPushConstant pc{
            .tileBufferSize = {blurTiledX, blurTiledY},
            .tileMaxIndex = graph.GetSampledImageViewDescriptorIndex(tiledMax),
            .neighborMaxIndex = graph.GetStorageImageViewDescriptorIndex(tiledNeighborMax),
            .dilationRadius = dilationRadius,
            .tileListBuffer = graph.GetBufferAddress(tileList),
            .indirectArgsBuffer = graph.GetBufferAddress(dispatchArgs),
            .velocityBufferSize = {width, height},
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("motion_blur_neighbor_max"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (blurTiledX + POST_PROCESS_MOTION_BLUR_CONVOLUTION_DISPATCH_X - 1) / POST_PROCESS_MOTION_BLUR_CONVOLUTION_DISPATCH_X;
        uint32_t yDispatch = (blurTiledY + POST_PROCESS_MOTION_BLUR_CONVOLUTION_DISPATCH_Y - 1) / POST_PROCESS_MOTION_BLUR_CONVOLUTION_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    // Static tiles keep this copy; the indirect reconstruction only touches listed tiles
    RenderPass& prefillPass = graph.AddPass("[Motion Blur] Output Prefill"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::PostProcessing);
    prefillPass.ReadCopyImage(input);
    prefillPass.WriteCopyImage(blurOutput);
    prefillPass.Execute([width, height, input, blurOutput](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        VkImageCopy2 copyRegion{};
        copyRegion.sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2;
        copyRegion.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copyRegion.srcSubresource.layerCount = 1;
        copyRegion.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copyRegion.dstSubresource.layerCount = 1;
        copyRegion.extent = {width, height, 1};

        VkCopyImageInfo2 copyInfo{};
        copyInfo.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2;
        copyInfo.srcImage = graph.GetImageHandle(input);
        copyInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        copyInfo.dstImage = graph.GetImageHandle(blurOutput);
        copyInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        copyInfo.regionCount = 1;
        copyInfo.pRegions = &copyRegion;
        vkCmdCopyImage2(cmd, &copyInfo);
    });

    RenderPass& motionBlurReconstructionPass = graph.AddPass("[Motion Blur] Reconstruction"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    motionBlurReconstructionPass.ReadSampledImage(input);
    motionBlurReconstructionPass.ReadSampledImage(velocity);
    motionBlurReconstructionPass.ReadSampledImage(tiledNeighborMax);
    motionBlurReconstructionPass.ReadIndirectBuffer(dispatchArgs);
    motionBlurReconstructionPass.ReadBuffer(tileList);
    motionBlurReconstructionPass.WriteStorageImage(blurOutput);
    motionBlurReconstructionPass.Execute([width, height, input, pipelines, velocity, tiledNeighborMax, dispatchArgs, tileList, blurOutput, velocityScale, depthScale,
                                          maxRadiusPx](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        MotionBlurReconstructionPushConstant pc{
            .tileListBuffer = graph.GetBufferAddress(tileList),
            .srcBufferSize = {width, height},
            .sceneColorIndex = graph.GetSampledImageViewDescriptorIndex(input),
            .velocityBufferIndex = graph.GetSampledImageViewDescriptorIndex(velocity),
            .tileNeighborMaxIndex = graph.GetSampledImageViewDescriptorIndex(tiledNeighborMax),
            .outputIndex = graph.GetStorageImageViewDescriptorIndex(blurOutput),
            .velocityScale = velocityScale,
            .depthScale = depthScale,
            .maxRadiusPx = maxRadiusPx,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("motion_blur_reconstruction"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatchIndirect(cmd, graph.GetBufferHandle(dispatchArgs), 0);
    });

    return blurOutput;
}

RDGTexture PPBloom(PostProcessContext& ctx, RDGTexture input)
{
    if (!ctx.config.bBloomEnabled) { return input; }
    RenderGraph& graph = ctx.graph;
    const SceneResources& scene = ctx.scene;
    const uint32_t width = ctx.extent.width;
    const uint32_t height = ctx.extent.height;
    PipelineManager* pipelines = ctx.pipelines;
    float bloomThreshold = ctx.config.bloomThreshold;
    float bloomSoftThreshold = ctx.config.bloomSoftThreshold;
    float bloomRadius = ctx.config.bloomRadius;
    float bloomClamp = ctx.config.bloomClamp;
    float targetLuminance = ctx.config.exposureTargetLuminance;

    // Chain lives at half res; mip 0 is the fused threshold + first downsample
    const uint32_t halfWidth = std::max(1u, width / 2);
    const uint32_t halfHeight = std::max(1u, height / 2);
    const uint32_t numMips = BloomMipCount(width);
    const RDGTexture bloomChain = graph.CreateTexture("bloom_chain"_sid, TextureInfo{COLOR_ATTACHMENT_FORMAT, halfWidth, halfHeight, numMips}, std::nullopt, true);
    ctx.bloomChain = bloomChain;

    RenderPass& thresholdPass = graph.AddPass("[Bloom] Threshold"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    thresholdPass.ReadSampledImage(input);
    thresholdPass.ReadBuffer(scene.luminance);
    thresholdPass.ReadWriteImage(bloomChain);
    thresholdPass.Execute([&scene, width, height, halfWidth, halfHeight, input, bloomChain, pipelines, bloomThreshold, bloomSoftThreshold, bloomClamp, targetLuminance, preExposure = ctx.preExposure](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        BloomThresholdPushConstant pc{
            .outputExtent = {halfWidth, halfHeight},
            .inputExtent = {width, height},
            .inputColorIndex = graph.GetSampledImageViewDescriptorIndex(input),
            .outputIndex = graph.GetStorageImageViewDescriptorIndex(bloomChain, 0),
            .luminanceBufferAddress = graph.GetBufferAddress(scene.luminance),
            .threshold = bloomThreshold,
            .softThreshold = bloomSoftThreshold,
            .clampValue = bloomClamp,
            .targetLuminance = targetLuminance,
            .preExposure = preExposure,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("bloom_threshold"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (halfWidth + POST_PROCESS_BLOOM_DISPATCH_X - 1) / POST_PROCESS_BLOOM_DISPATCH_X;
        uint32_t yDispatch = (halfHeight + POST_PROCESS_BLOOM_DISPATCH_Y - 1) / POST_PROCESS_BLOOM_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    for (uint32_t i = 0; i + 1 < numMips; ++i) {
        uint32_t srcWidth = std::max(1u, halfWidth >> i);
        uint32_t srcHeight = std::max(1u, halfHeight >> i);
        uint32_t mipWidth = std::max(1u, halfWidth >> (i + 1));
        uint32_t mipHeight = std::max(1u, halfHeight >> (i + 1));

        Core::InlineString<32> passName = Core::InlineString<32>::Format("[Bloom] Downsample %u", i);
        RenderPass& downsamplePass = graph.AddPass(StringID(passName.c_str(), passName.Size()), VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
        downsamplePass.ReadWriteImage(bloomChain);
        downsamplePass.Execute([srcWidth, srcHeight, mipWidth, mipHeight, srcMip = i, dstMip = i + 1, bloomChain, pipelines](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
            BloomDownsamplePushConstant pc{
                .outputExtent = {mipWidth, mipHeight},
                .inputExtent = {srcWidth, srcHeight},
                .inputIndex = graph.GetSampledImageViewDescriptorIndex(bloomChain),
                .outputIndex = graph.GetStorageImageViewDescriptorIndex(bloomChain, dstMip),
                .srcMipLevel = srcMip,
            };

            const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("bloom_downsample"_sid);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
            vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            uint32_t xDispatch = (mipWidth + POST_PROCESS_BLOOM_DISPATCH_X - 1) / POST_PROCESS_BLOOM_DISPATCH_X;
            uint32_t yDispatch = (mipHeight + POST_PROCESS_BLOOM_DISPATCH_Y - 1) / POST_PROCESS_BLOOM_DISPATCH_Y;
            vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
        });
    }

    for (int32_t i = static_cast<int32_t>(numMips) - 2; i >= 0; --i) {
        uint32_t mipWidth = std::max(1u, halfWidth >> i);
        uint32_t mipHeight = std::max(1u, halfHeight >> i);
        uint32_t lowerWidth = std::max(1u, halfWidth >> (i + 1));
        uint32_t lowerHeight = std::max(1u, halfHeight >> (i + 1));

        Core::InlineString<32> passName = Core::InlineString<32>::Format("[Bloom] Upsample %d", i);
        RenderPass& upsamplePass = graph.AddPass(StringID(passName.c_str(), passName.Size()), VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
        upsamplePass.ReadWriteImage(bloomChain);
        upsamplePass.Execute([mipWidth, mipHeight, lowerWidth, lowerHeight, dstMip = i, lowerMip = i + 1, bloomChain, pipelines, bloomRadius](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
            BloomUpsamplePushConstant pc{
                .outputExtent = {mipWidth, mipHeight},
                .lowerExtent = {lowerWidth, lowerHeight},
                .inputIndex = graph.GetSampledImageViewDescriptorIndex(bloomChain),
                .outputIndex = graph.GetStorageImageViewDescriptorIndex(bloomChain, dstMip),
                .lowerMipLevel = static_cast<uint32_t>(lowerMip),
                .higherMipLevel = static_cast<uint32_t>(dstMip),
                .radius = bloomRadius,
            };

            const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("bloom_upsample"_sid);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
            vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            uint32_t xDispatch = (mipWidth + POST_PROCESS_BLOOM_DISPATCH_X - 1) / POST_PROCESS_BLOOM_DISPATCH_X;
            uint32_t yDispatch = (mipHeight + POST_PROCESS_BLOOM_DISPATCH_Y - 1) / POST_PROCESS_BLOOM_DISPATCH_Y;
            vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
        });
    }

    return input;
}

PaniniParams ComputePaniniParams(const Render::PostProcessConfiguration& config, float fovRadians, float aspect)
{
    PaniniParams panini{};
    panini.strength = config.bPaniniEnabled ? std::clamp(config.paniniStrength, 0.0f, 1.0f) : 0.0f;
    if (panini.strength > 0.0f) {
        const float d = panini.strength;
        const float horizontalFov = 2.0f * std::atan(std::tan(fovRadians * 0.5f) * aspect);
        const float f = std::tan(horizontalFov * 0.5f);
        panini.b = f * (d + 1.0f) / (d * std::sqrt(1.0f + f * f) + 1.0f);
        panini.verticalFocalLength = 1.0f / std::tan(fovRadians * 0.5f);
    }
    return panini;
}

// Mirrors the remap at the top of post_process_finalize.slang
bool PaniniDisplayToSourceUv(const PaniniParams& panini, float aspect, float& u, float& v)
{
    if (panini.strength <= 0.0f) { return true; }

    const float d = panini.strength;
    const float d2 = d * d;
    const float tcX = (u * 2.0f - 1.0f) * panini.b;
    const float tcY = (v * 2.0f - 1.0f) / aspect * panini.b;

    const float k = tcX * tcX / ((d + 1.0f) * (d + 1.0f));
    const float discriminant = k * k * d2 - (k + 1.0f) * (k * d2 - 1.0f);
    if (discriminant < 0.0f) { return false; }

    const float cosPhi = (-k * d + std::sqrt(discriminant)) / (k + 1.0f);
    const float s = (d + 1.0f) / (d + cosPhi);
    const float tanTheta = tcY / s;

    float sinPhi = std::sqrt(std::max(0.0f, 1.0f - cosPhi * cosPhi));
    if (tcX < 0.0f) { sinPhi = -sinPhi; }

    u =(sinPhi / cosPhi / aspect * panini.verticalFocalLength) * 0.5f + 0.5f;
    v = (tanTheta / cosPhi * panini.verticalFocalLength) * 0.5f + 0.5f;
    return u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
}

RDGTexture PPFinalize(PostProcessContext& ctx, RDGTexture input)
{
    RenderGraph& graph = ctx.graph;
    const SceneResources& scene = ctx.scene;
    const uint32_t width = ctx.extent.width;
    const uint32_t height = ctx.extent.height;
    PipelineManager* pipelines = ctx.pipelines;
    const Render::PostProcessConfiguration& config = ctx.config;

    const bool bBloomEnabled = config.bBloomEnabled;
    const float aspect = static_cast<float>(width) / static_cast<float>(height);

    PostProcessFinalizePushConstant constants{};
    constants.outputExtent = {width, height};
    constants.tonemapOperator = config.tonemapOperator;
    constants.targetLuminance = config.exposureTargetLuminance;
    constants.exposureBias = (config.bColorGradingEnabled ? std::exp2(config.colorGradingExposure) : 1.0f) / ctx.preExposure;
    constants.bloomIntensity = config.bloomIntensity / static_cast<float>(BloomMipCount(width));
    constants.aspect = aspect;

    switch (config.tonemapOperator) {
        case 1: constants.params0.x = config.hableParams.whitePoint; break;
        case 2: constants.params0.x = config.reinhardParams.whitePoint; break;
        case 7:
            constants.params0 = glm::vec4(config.uchimuraParams.P, config.uchimuraParams.a, config.uchimuraParams.m, config.uchimuraParams.l);
            constants.params1 = glm::vec4(config.uchimuraParams.c, config.uchimuraParams.b, 0.0f, 0.0f);
            break;
        case 9: constants.params0 = glm::vec4(config.agxParams.minEV, config.agxParams.maxEV, 0.0f, 0.0f); break;
        case 10: constants.params0 = glm::vec4(config.khronosParams.startCompression, config.khronosParams.desaturation, 0.0f, 0.0f); break;
        default: break;
    }

    const bool bGradingActive = config.bColorGradingEnabled &&
        (config.colorGradingContrast != 1.0f || config.colorGradingSaturation != 1.0f || config.colorGradingTemperature != 0.0f || config.colorGradingTint != 0.0f);
    glm::mat3 wb(1.0f);
    if (bGradingActive && (config.colorGradingTemperature != 0.0f || config.colorGradingTint != 0.0f)) {
        wb = ComputeWhiteBalanceMatrix(config.colorGradingTemperature, config.colorGradingTint);
    }
    constants.wbRow0 = glm::vec4(wb[0][0], wb[1][0], wb[2][0], 0.0f);
    constants.wbRow1 = glm::vec4(wb[0][1], wb[1][1], wb[2][1], 0.0f);
    constants.wbRow2 = glm::vec4(wb[0][2], wb[1][2], wb[2][2], 0.0f);
    constants.contrast = config.colorGradingContrast;
    constants.saturation = config.colorGradingSaturation;

    constants.vignetteStrength = config.bVignetteEnabled ? config.vignetteStrength : 0.0f;
    constants.vignetteRadius = config.vignetteRadius;
    constants.vignetteSmoothness = std::max(config.vignetteSmoothness, 1e-4f);
    constants.vignetteRoundness = std::clamp(config.vignetteRoundness, 0.0f, 1.0f);
    constants.chromaticAberrationStrength = config.bChromaticAberrationEnabled ? std::max(config.chromaticAberrationStrength, 0.0f) : 0.0f;

    const PaniniParams panini = ComputePaniniParams(config, ctx.view.mainView.currentViewData.fovRadians, aspect);
    constants.paniniStrength = panini.strength;
    constants.paniniB = panini.b;
    constants.paniniVerticalFocalLength = panini.verticalFocalLength;

    constants.flags = (bBloomEnabled ? POST_PROCESS_FINALIZE_FLAG_BLOOM : 0u) |
                      (bGradingActive ? POST_PROCESS_FINALIZE_FLAG_GRADING : 0u);

    const RDGTexture tonemapOutput = graph.CreateTexture("tonemap_output"_sid, TextureInfo{COLOR_ATTACHMENT_FORMAT, width, height, 1}, std::nullopt, true);
    const RDGTexture bloomChain = ctx.bloomChain;
    RenderPass& finalizePass = graph.AddPass("[Finalize] Tonemap + Grade + Lens"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    finalizePass.ReadSampledImage(input);
    if (bBloomEnabled) { finalizePass.ReadSampledImage(bloomChain); }
    finalizePass.ReadBuffer(scene.luminance);
    finalizePass.WriteStorageImage(tonemapOutput);
    finalizePass.Execute([&scene, constants, input, tonemapOutput, bloomChain, pipelines, bBloomEnabled](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        PostProcessFinalizePushConstant pc = constants;
        pc.srcImageIndex = graph.GetSampledImageViewDescriptorIndex(input);
        pc.dstImageIndex = graph.GetStorageImageViewDescriptorIndex(tonemapOutput);
        pc.bloomImageIndex = bBloomEnabled ? graph.GetSampledImageViewDescriptorIndex(bloomChain) : 0u;
        pc.luminanceBufferAddress = graph.GetBufferAddress(scene.luminance);

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("post_process_finalize"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (pc.outputExtent.x + POST_PROCESS_FINALIZE_DISPATCH_X - 1) / POST_PROCESS_FINALIZE_DISPATCH_X;
        uint32_t yDispatch = (pc.outputExtent.y + POST_PROCESS_FINALIZE_DISPATCH_Y - 1) / POST_PROCESS_FINALIZE_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    return tonemapOutput;
}

RDGTexture PPCompose(PostProcessContext& ctx, RDGTexture input)
{
    const Render::PostProcessConfiguration& config = ctx.config;
    const float sharpenStrength = config.bSharpeningEnabled ? std::max(config.sharpeningStrength, 0.0f) : 0.0f;
    const float grainStrength = config.bFilmGrainEnabled ? std::max(config.grainStrength, 0.0f) : 0.0f;
    const bool bDisplayResolution = ctx.extent.width == ctx.displayExtent.width && ctx.extent.height == ctx.displayExtent.height;
    const float ditherStrength = (config.bDitherEnabled && bDisplayResolution) ? std::max(config.ditherStrength, 0.0f) : 0.0f;
    if (sharpenStrength <= 0.0f && grainStrength <= 0.0f && ditherStrength <= 0.0f) { return input; }

    RenderGraph& graph = ctx.graph;
    const uint32_t width = ctx.extent.width;
    const uint32_t height = ctx.extent.height;
    PipelineManager* pipelines = ctx.pipelines;
    const float grainSize = std::max(config.grainSize, 1.0f);
    const float grainResponse = std::clamp(config.grainResponse, 0.0f, 1.0f);
    const uint32_t frameIndex = static_cast<uint32_t>(ctx.frameNumber);

    const RDGTexture composeOutput = graph.CreateTexture("post_process_output"_sid, TextureInfo{COLOR_ATTACHMENT_FORMAT, width, height, 1}, std::nullopt, true);
    RenderPass& composePass = graph.AddPass("[Compose] Sharpen + Grain + Dither"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    composePass.ReadSampledImage(input);
    composePass.WriteStorageImage(composeOutput);
    composePass.Execute([width, height, input, composeOutput, pipelines, sharpenStrength, grainStrength, grainSize, grainResponse, ditherStrength, frameIndex](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        PostProcessComposePushConstant pc{
            .outputExtent = {width, height},
            .inputIndex = graph.GetSampledImageViewDescriptorIndex(input),
            .outputIndex = graph.GetStorageImageViewDescriptorIndex(composeOutput),
            .sharpenStrength = sharpenStrength,
            .grainStrength = grainStrength,
            .grainSize = grainSize,
            .grainResponse = grainResponse,
            .ditherStrength = ditherStrength,
            .frameIndex = frameIndex,
        };

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("post_process_compose"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (width + POST_PROCESS_COMPOSE_DISPATCH_X - 1) / POST_PROCESS_COMPOSE_DISPATCH_X;
        uint32_t yDispatch = (height + POST_PROCESS_COMPOSE_DISPATCH_Y - 1) / POST_PROCESS_COMPOSE_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    return composeOutput;
}

RDGTexture PPScreenFade(RenderGraph& graph, PipelineManager* pipelines, const Render::ScreenFadeState& fade, Core::Extent2D extent, RDGTexture input)
{
    if (fade.mode == Render::ScreenFadeMode::None || fade.progress <= 0.0f) { return input; }

    const uint32_t width = extent.width;
    const uint32_t height = extent.height;

    ScreenFadePushConstant constants{};
    constants.outputExtent = {width, height};
    constants.center = fade.center;
    constants.direction = fade.direction;
    constants.color = glm::vec4(fade.color, 1.0f);
    constants.progress = std::clamp(fade.progress, 0.0f, 1.0f);
    constants.softness = std::max(fade.softness, 0.0f);
    constants.aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
    constants.mode = static_cast<uint32_t>(fade.mode);

    const RDGTexture fadeOutput = graph.CreateTexture("screen_fade_output"_sid, TextureInfo{COLOR_ATTACHMENT_FORMAT, width, height, 1}, std::nullopt, true);
    RenderPass& fadePass = graph.AddPass("[Screen Fade] Overlay"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, Render::RenderCategory::PostProcessing);
    fadePass.ReadSampledImage(input);
    fadePass.WriteStorageImage(fadeOutput);
    fadePass.Execute([constants, input, fadeOutput, pipelines](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        ScreenFadePushConstant pc = constants;
        pc.inputIndex = graph.GetSampledImageViewDescriptorIndex(input);
        pc.outputIndex = graph.GetStorageImageViewDescriptorIndex(fadeOutput);

        const PipelineEntry* pipelineEntry = pipelines->GetPipelineEntry("screen_fade"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        uint32_t xDispatch = (pc.outputExtent.x + SCREEN_FADE_DISPATCH_X - 1) / SCREEN_FADE_DISPATCH_X;
        uint32_t yDispatch = (pc.outputExtent.y + SCREEN_FADE_DISPATCH_Y - 1) / SCREEN_FADE_DISPATCH_Y;
        vkCmdDispatch(cmd, xDispatch, yDispatch, 1);
    });

    return fadeOutput;
}
} // Render
