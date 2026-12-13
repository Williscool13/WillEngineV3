//
// Created by William on 2026-05-06.
//

#ifndef WILL_ENGINE_VK_PIPELINE_STATS_H
#define WILL_ENGINE_VK_PIPELINE_STATS_H

#include <volk.h>

#include "core/containers/array.h"
#include "render/interface/render_interface.h"

namespace Render
{
struct VulkanContext;

struct PipelineStatsResults
{
    uint64_t fragmentInvocations{};
    uint64_t computeInvocations{};
    uint64_t meshInvocations{};
};

/**
 * One pipeline-statistics query pool per frame-in-flight, one query per graphics command buffer of the frame; Collect sums them.
 *
 * Call order each frame (render thread only):
 *   `Collect` after vkWaitForFences
 *   `Begin` after vkBeginCommandBuffer
 *   `End` before vkEndCommandBuffer
 */
struct PipelineStatsQueryPool
{
    static constexpr VkQueryPipelineStatisticFlags BASE_STAT_FLAGS =
        VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT | // index 0
        VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;   // index 1

    static constexpr uint32_t MAX_STAT_COUNT = 3;
    static constexpr uint32_t PART_COUNT = 2;

    void Init(VulkanContext* context);
    void Destroy(VkDevice device, const VkAllocationCallbacks* hostAllocCallbacks);

    /**
     * Reads results from the completed frame slot and writes them into scratch.
     * @param device
     * @param frameIndex Frame-in-flight index whose fence has just been waited on.
     */
    PipelineStatsResults Collect(VkDevice device, uint32_t frameIndex);

    /**
     * @param cmd Command buffer that has been begun.
     * @param frameIndex Current frame-in-flight index.
     * @param part which of the frame's graphics command buffers, below PART_COUNT
     */
    void Begin(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t part);

    /**
     * @param cmd
     * @param frameIndex
     * @param part
     */
    void End(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t part);

private:
    VkQueryPipelineStatisticFlags statFlags{};
    uint32_t statCount{};
    bool bMeshShaderQueriesEnabled{};
    Core::Array<VkQueryPool, Render::FRAME_BUFFER_COUNT> pools{};
    Core::Array<uint32_t, Render::FRAME_BUFFER_COUNT> partsRunning{};
    Core::Array<uint32_t, Render::FRAME_BUFFER_COUNT> partsEnded{};
};
} // Render

#endif //WILL_ENGINE_VK_PIPELINE_STATS_H
