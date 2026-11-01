//
// Created by William on 2026-06-03.
//

#include "render/passes/scene_passes.h"

#include <tracy/Tracy.hpp>

#include "render/render_utils.h"
#include "render/pipelines/pipeline_data.h"
#include "render/pipelines/pipeline_manager.h"
#include "render/render-graph/render_pass.h"
#include "render/vulkan/vk_helpers.h"

namespace Render
{
void SetupSkyboxRendering(RenderGraph& graph,
                          PipelineManager* pipelineManager,
                          const Render::ViewFamily& viewFamily,
                          Core::Extent2D renderExtent,
                          const RenderTargets& targets,
                          const SceneResources& scene,
                          uint32_t sceneIndex)
{
    ZoneScoped;
    const PipelineEntry* skyboxEntry = pipelineManager->GetPipelineEntry("environment_skybox"_sid);
    if (!skyboxEntry || skyboxEntry->pipeline == VK_NULL_HANDLE) { return; }

    RenderPass& skyboxPass = graph.AddPass(
        "Skybox"_sid, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, RenderCategory::Scene);
    skyboxPass.ReadBuffer(scene.sceneData);
    skyboxPass.WriteColorAttachment(targets.colorOutput);
    skyboxPass.ReadWriteDepthAttachment(targets.depthStencil);
    skyboxPass.Execute([&, pipelineManager, renderExtent, sceneIndex,
            outputColor = targets.colorOutput, depthStencil = targets.depthStencil, skyboxIndex = viewFamily.settings.skyboxIndex, skyboxLOD = viewFamily.settings.skyboxLOD, skyIntensity = viewFamily.settings.iblIntensity](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
            VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            VkRect2D scissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
            vkCmdSetScissor(cmd, 0, 1, &scissor);

            auto colorAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(outputColor), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            auto depthAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(depthStencil), nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

            Core::Array<VkRenderingAttachmentInfo, 1> colorAttachments{colorAttachment};
            VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, colorAttachments.Data(), 1, &depthAttachment, nullptr);
            vkCmdBeginRendering(cmd, &renderInfo);

            EnvironmentSkyboxPushConstant pc{
                .sceneData = graph.GetBufferAddress(scene.sceneData),
                .sceneDataIndex = sceneIndex,
                .cubemapIndex = skyboxIndex,
                .skyboxLOD = skyboxLOD,
                .intensity = skyIntensity,
            };

            const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("environment_skybox"_sid);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineEntry->pipeline);
            vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);

            vkCmdDraw(cmd, 3, 1, 0, 0);

            vkCmdEndRendering(cmd);
        });
}

void SetupTextForwardPass(RenderGraph& graph,
                          PipelineManager* pipelineManager,
                          const Render::ViewFamily& viewFamily,
                          Core::Extent2D renderExtent,
                          const RenderTargets& targets,
                          const SceneResources& scene)
{
    ZoneScoped;
    if (viewFamily.text.worldGlyphQuads.IsEmpty()) { return; }
    if (!scene.textGlyphQuads.IsValid() || !scene.textInstances.IsValid() || !scene.textMaterials.IsValid() || !scene.fontCurves.IsValid()) { return; }

    const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("text_default"_sid);
    if (!pipelineEntry) { return; }

    RenderPass& textPass = graph.AddPass("Text Forward"_sid, VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, Render::RenderCategory::Scene);
    textPass.ReadBuffer(scene.sceneData);
    textPass.ReadBuffer(scene.textGlyphQuads);
    textPass.ReadBuffer(scene.textInstances);
    textPass.ReadBuffer(scene.textMaterials);
    textPass.ReadBuffer(scene.models);
    textPass.ReadBuffer(scene.fontCurves);
    //textPass.ReadDepthAttachment(targets.depthStencil);
    textPass.ReadWriteDepthAttachment(targets.depthStencil);
    textPass.WriteColorAttachment(targets.colorOutput);
#if WILL_EDITOR
    textPass.WriteColorAttachment(targets.stableId);
#endif
    textPass.Execute([&, renderExtent, pipelineEntry, colorOutput = targets.colorOutput, depthOutput = targets.depthStencil, stableId = targets.stableId](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        VkRect2D scissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
        vkCmdSetScissor(cmd, 0, 1, &scissor);

        VkImageView colorView = graph.GetImageViewHandle(colorOutput);
        VkImageView depthView = graph.GetImageViewHandle(depthOutput);
        VkRenderingAttachmentInfo colorAttachment = VkHelpers::RenderingAttachmentInfo(colorView, nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        // VkRenderingAttachmentInfo depthAttachment = VkHelpers::RenderingAttachmentInfo(depthView, nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        VkRenderingAttachmentInfo depthAttachment = VkHelpers::RenderingAttachmentInfo(depthView, nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
#if WILL_EDITOR
        VkRenderingAttachmentInfo stableIdAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(stableId), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const VkRenderingAttachmentInfo colorAttachments[] = {colorAttachment, stableIdAttachment};
        VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, colorAttachments, 2, &depthAttachment, nullptr);
#else
        VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, &depthAttachment, nullptr);
#endif
        vkCmdBeginRendering(cmd, &renderInfo);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineEntry->pipeline);

        VkDeviceAddress sceneDataAddr = graph.GetBufferAddress(scene.sceneData);
        VkDeviceAddress glyphQuadsAddr = graph.GetBufferAddress(scene.textGlyphQuads);
        VkDeviceAddress instAddr = graph.GetBufferAddress(scene.textInstances);
        VkDeviceAddress modelAddr = graph.GetBufferAddress(scene.models);
        VkDeviceAddress matAddr = graph.GetBufferAddress(scene.textMaterials);
        VkDeviceAddress fontCurveAddr = graph.GetBufferAddress(scene.fontCurves);

        for (const Render::TextDrawCall& dc : viewFamily.text.textDrawCalls) {
            uint32_t groupCount = (dc.quadCount + 15) / 16;
            TextRenderPushConstant pc{
                .sceneData = sceneDataAddr,
                .worldGlyphQuads = glyphQuadsAddr,
                .textInstanceData = instAddr,
                .modelBuffer = modelAddr,
                .textMaterialBuffer = matAddr,
                .fontCurveTexels = fontCurveAddr + dc.fontCurveByteOffset,
                .quadOffset = dc.quadOffset,
                .quadCount = dc.quadCount,
                .textMaterialIndex = dc.textMaterialIndex,
                .sceneDataIndex = 0,
                .fontAtlasIndex = dc.fontAtlasIndex,
                .sdfGridDims = dc.sdfGridDims,
            };
            vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(TextRenderPushConstant), &pc);
            vkCmdDrawMeshTasksEXT(cmd, groupCount, 1, 1);
        }

        vkCmdEndRendering(cmd);
    });
}

void SetupSpritesPass(RenderGraph& graph, PipelineManager* pipelineManager, const Render::ViewFamily& viewFamily, Core::Extent2D renderExtent, const RenderTargets& targets, const SceneResources& scene)
{
    ZoneScoped;
    if (viewFamily.spriteDraws.spriteBatches.IsEmpty()) {
        return;
    }

    auto& spritesPass = graph.AddPass("Sprites"_sid, VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, Render::RenderCategory::Scene);
    spritesPass.ReadBuffer(scene.sceneData);
    spritesPass.ReadBuffer(scene.sprites);
    spritesPass.ReadWriteDepthAttachment(targets.depthStencil);
    spritesPass.WriteColorAttachment(targets.colorOutput);
#if WILL_EDITOR
    spritesPass.WriteColorAttachment(targets.stableId);
#endif
    spritesPass.Execute([&, renderExtent, pipelineManager, outputColor = targets.colorOutput, depthTarget = targets.depthStencil, stableId = targets.stableId](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        VkRect2D scissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
        vkCmdSetScissor(cmd, 0, 1, &scissor);

        VkRenderingAttachmentInfo colorAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(outputColor), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo depthAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(depthTarget), nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
#if WILL_EDITOR
        VkRenderingAttachmentInfo stableIdAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(stableId), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const VkRenderingAttachmentInfo colorAttachments[] = {colorAttachment, stableIdAttachment};
        VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, colorAttachments, 2, &depthAttachment, nullptr);
#else
        VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, &depthAttachment, nullptr);
#endif
        vkCmdBeginRendering(cmd, &renderInfo);

        const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("sprites"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineEntry->pipeline);

        const VkDeviceAddress sceneDataAddr = graph.GetBufferAddress(scene.sceneData);
        const VkDeviceAddress spritesAddr = graph.GetBufferAddress(scene.sprites);

        for (const Render::SpriteBatch& batch : viewFamily.spriteDraws.spriteBatches) {
            SpritePushConstant pc{
                .sceneData = sceneDataAddr,
                .sprites = spritesAddr,
                .spriteCount = batch.count,
                .spriteOffset = batch.offset,
                .textureIndex = batch.textureIndex,
                .samplerIndex = batch.samplerIndex,
                .sceneDataIndex = 0,
            };
            vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SpritePushConstant), &pc);

            const uint32_t groupCount = (batch.count + 31) / 32;
            vkCmdDrawMeshTasksEXT(cmd, groupCount, 1, 1);
        }

        vkCmdEndRendering(cmd);
    });
}
} // Render
