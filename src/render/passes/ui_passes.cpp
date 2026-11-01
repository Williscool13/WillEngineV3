//
// Created by William on 2026-06-03.
//

#include "render/passes/ui_passes.h"

#include <tracy/Tracy.hpp>

#include "render/render_utils.h"
#include "render/pipelines/pipeline_data.h"
#include "render/pipelines/pipeline_manager.h"
#include "render/render-graph/render_pass.h"
#include "render/vulkan/vk_helpers.h"
#include "render/vulkan/vk_config.h"

namespace Render
{
void SetupUIRender(RenderGraph& graph, PipelineManager* pipelineManager, const Render::ViewFamily& viewFamily, Core::Extent2D renderExtent, const SceneResources& scene, RDGTexture targetImage)
{
    ZoneScoped;
    if (viewFamily.ui.uiDrawList.IsEmpty()) { return; }

    const bool bHasText = !viewFamily.ui.uiGlyphQuads.IsEmpty() && scene.uiGlyphQuads.IsValid() && scene.fontCurves.IsValid();

    RenderPass& uiPass = graph.AddPass("UI Render"_sid, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, Render::RenderCategory::UI);
    if (bHasText) {
        uiPass.ReadBuffer(scene.uiGlyphQuads);
        uiPass.ReadBuffer(scene.fontCurves);
    }
    uiPass.WriteColorAttachment(targetImage);
    uiPass.Execute([&, renderExtent, targetImage, pipelineManager, bHasText](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        // Y-flipped viewport: blit to swapchain inverts Y, so pre-invert here to cancel it out
        VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
        viewport.y = static_cast<float>(renderExtent.height);
        viewport.height = -static_cast<float>(renderExtent.height);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        const VkRect2D fullScissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
        vkCmdSetScissor(cmd, 0, 1, &fullScissor);

        const VkRenderingAttachmentInfo colorAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(targetImage), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, nullptr, nullptr);
        vkCmdBeginRendering(cmd, &renderInfo);

        const VkDeviceAddress glyphQuadsAddr = bHasText ? graph.GetBufferAddress(scene.uiGlyphQuads) : 0;
        const VkDeviceAddress fontCurveAddr = bHasText ? graph.GetBufferAddress(scene.fontCurves) : 0;

        const PipelineEntry* rectPipeline = pipelineManager->GetPipelineEntry("ui_rect_default"_sid);
        const PipelineEntry* imagePipeline = pipelineManager->GetPipelineEntry("ui_image_default"_sid);
        const PipelineEntry* textPipeline = pipelineManager->GetPipelineEntry("ui_text_default"_sid);
        const PipelineEntry* borderPipeline = pipelineManager->GetPipelineEntry("ui_border_default"_sid);

        Render::UICommandType boundPipeline = Render::UICommandType::ScissorPop; // sentinel: nothing bound
        glm::vec4 overlayColor{1.0f, 1.0f, 1.0f, 1.0f};

        for (const Render::UIDrawCommand& drawCmd : viewFamily.ui.uiDrawList) {
            switch (drawCmd.type) {
                case Render::UICommandType::ScissorPush:
                {
                    const Render::UIScissorCommand& s = drawCmd.scissor;
                    int32_t x = s.x;
                    int32_t y = static_cast<int32_t>(renderExtent.height) - s.y - static_cast<int32_t>(s.height);
                    int32_t w = static_cast<int32_t>(s.width);
                    int32_t h = static_cast<int32_t>(s.height);
                    if (x < 0) { w += x; x = 0; }
                    if (y < 0) { h += y; y = 0; }
                    if (x + w > static_cast<int32_t>(renderExtent.width)) { w = static_cast<int32_t>(renderExtent.width) - x; }
                    if (y + h > static_cast<int32_t>(renderExtent.height)) { h = static_cast<int32_t>(renderExtent.height) - y; }
                    w = w > 0 ? w : 0;
                    h = h > 0 ? h : 0;
                    const VkRect2D scissor{{x, y}, {static_cast<uint32_t>(w), static_cast<uint32_t>(h)}};
                    vkCmdSetScissor(cmd, 0, 1, &scissor);
                    break;
                }
                case Render::UICommandType::ScissorPop:
                {
                    vkCmdSetScissor(cmd, 0, 1, &fullScissor);
                    break;
                }
                case Render::UICommandType::OverlayPush:
                {
                    const float4& c = drawCmd.overlay.color;
                    overlayColor = {c.x, c.y, c.z, c.w};
                    break;
                }
                case Render::UICommandType::OverlayPop:
                {
                    overlayColor = {1.0f, 1.0f, 1.0f, 1.0f};
                    break;
                }
                case Render::UICommandType::Rect:
                {
                    if (boundPipeline != Render::UICommandType::Rect) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rectPipeline->pipeline);
                        boundPipeline = Render::UICommandType::Rect;
                    }
                    const Render::UIRectDrawCall& r = drawCmd.rect;
                    const float fw = static_cast<float>(renderExtent.width);
                    const float fh = static_cast<float>(renderExtent.height);
                    UIRectRenderPushConstant pc{
                        .color = {r.color.x * overlayColor.x, r.color.y * overlayColor.y, r.color.z * overlayColor.z, r.color.w * overlayColor.w},
                        .ndcMin = {r.pxMin.x / fw * 2.0f - 1.0f, r.pxMin.y / fh * 2.0f - 1.0f},
                        .ndcMax = {r.pxMax.x / fw * 2.0f - 1.0f, r.pxMax.y / fh * 2.0f - 1.0f},
                        .cornerRadius = r.cornerRadius,
                        .pxMin = r.pxMin,
                        .pxMax = r.pxMax,
                    };
                    vkCmdPushConstants(cmd, rectPipeline->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UIRectRenderPushConstant), &pc);
                    vkCmdDraw(cmd, 4, 1, 0, 0);
                    break;
                }
                case Render::UICommandType::Image:
                {
                    if (boundPipeline != Render::UICommandType::Image) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imagePipeline->pipeline);
                        boundPipeline = Render::UICommandType::Image;
                    }
                    const Render::UIRenderCommandImage& uiCmd = drawCmd.image;
                    const float fw = static_cast<float>(renderExtent.width);
                    const float fh = static_cast<float>(renderExtent.height);
                    UIImagePushConstant pc{
                        .ndcMin = {uiCmd.pxMin.x / fw * 2.0f - 1.0f, uiCmd.pxMin.y / fh * 2.0f - 1.0f},
                        .ndcMax = {uiCmd.pxMax.x / fw * 2.0f - 1.0f, uiCmd.pxMax.y / fh * 2.0f - 1.0f},
                        .uvMin = {uiCmd.uvMin.x, uiCmd.uvMin.y},
                        .uvMax = {uiCmd.uvMax.x, uiCmd.uvMax.y},
                        .tintColor = {uiCmd.tintColor.x * overlayColor.x, uiCmd.tintColor.y * overlayColor.y, uiCmd.tintColor.z * overlayColor.z, uiCmd.tintColor.w * overlayColor.w},
                        .cornerRadius = uiCmd.cornerRadius,
                        .pxMin = uiCmd.pxMin,
                        .pxMax = uiCmd.pxMax,
                        .imageBindlessIndex = uiCmd.imageBindlessIndex,
                    };
                    vkCmdPushConstants(cmd, imagePipeline->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UIImagePushConstant), &pc);
                    vkCmdDraw(cmd, 4, 1, 0, 0);
                    break;
                }
                case Render::UICommandType::Border:
                {
                    if (boundPipeline != Render::UICommandType::Border) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, borderPipeline->pipeline);
                        boundPipeline = Render::UICommandType::Border;
                    }
                    const Render::UIBorderDrawCall& b = drawCmd.border;
                    const float fw = static_cast<float>(renderExtent.width);
                    const float fh = static_cast<float>(renderExtent.height);
                    UIBorderPushConstant pc{
                        .ndcMin = {b.pxMin.x / fw * 2.0f - 1.0f, b.pxMin.y / fh * 2.0f - 1.0f},
                        .ndcMax = {b.pxMax.x / fw * 2.0f - 1.0f, b.pxMax.y / fh * 2.0f - 1.0f},
                        .color = {b.color.x * overlayColor.x, b.color.y * overlayColor.y, b.color.z * overlayColor.z, b.color.w * overlayColor.w},
                        .borderWidths = b.borderWidths,
                        .cornerRadius = b.cornerRadius,
                        .pxMin = b.pxMin,
                        .pxMax = b.pxMax,
                    };
                    vkCmdPushConstants(cmd, borderPipeline->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UIBorderPushConstant), &pc);
                    vkCmdDraw(cmd, 4, 1, 0, 0);
                    break;
                }
                case Render::UICommandType::Text:
                {
                    if (!bHasText) { break; }
                    if (boundPipeline != Render::UICommandType::Text) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, textPipeline->pipeline);
                        boundPipeline = Render::UICommandType::Text;
                    }
                    UITextRenderPushConstant pc{
                        .uiGlyphQuads = glyphQuadsAddr,
                        .fontCurveTexels = fontCurveAddr + drawCmd.text.fontCurveByteOffset,
                        .colorTint = {overlayColor.x, overlayColor.y, overlayColor.z, overlayColor.w},
                        .quadOffset = drawCmd.text.quadOffset,
                        .quadCount = drawCmd.text.quadCount,
                    };
                    vkCmdPushConstants(cmd, textPipeline->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UITextRenderPushConstant), &pc);
                    vkCmdDraw(cmd, 4, drawCmd.text.quadCount, 0, 0);
                    break;
                }
            }
        }

        vkCmdEndRendering(cmd);
    });
}

void SetupSelectionOutlinePass(RenderGraph& graph, PipelineManager* pipelineManager, Core::Extent2D renderExtent, const RenderTargets& targets, uint64_t selectedStableId)
{
    ZoneScoped;
    RenderPass& outlinePass = graph.AddPass("Selection Outline"_sid, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, RenderCategory::UI);
    outlinePass.ReadStorageImage(targets.stableId);
    outlinePass.WriteStorageImage(targets.colorOutput);
    outlinePass.Execute([&, pipelineManager, renderExtent, selectedStableId, stableId = targets.stableId, outputColor = targets.colorOutput](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("selection_outline"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineEntry->pipeline);

        SelectionOutlinePushConstant pc{
            .selectedStableIdLo = static_cast<uint32_t>(selectedStableId & 0xFFFFFFFFu),
            .selectedStableIdHi = static_cast<uint32_t>(selectedStableId >> 32u),
            .extents = {renderExtent.width, renderExtent.height},
            .stableIdIndex = graph.GetStorageImageViewDescriptorIndex(stableId),
            .outputColorIndex = graph.GetStorageImageViewDescriptorIndex(outputColor),
        };
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (renderExtent.width + 15) / 16, (renderExtent.height + 15) / 16, 1);
    });
}
} // Render
