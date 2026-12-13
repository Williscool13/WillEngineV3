//
// Created by William on 2026-05-06.
//

#include "vk_pipeline_stats.h"

#include "vk_context.h"
#include "vk_utils.h"
#include "render/renderer_statistics.h"

namespace Render
{
void PipelineStatsQueryPool::Init(VulkanContext* context)
{
    statFlags = BASE_STAT_FLAGS;
    statCount = 2;
    bMeshShaderQueriesEnabled = context->bMeshShaderQueriesEnabled;
    if (bMeshShaderQueriesEnabled) {
        statFlags |= VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT;
        statCount = 3;
    }

    VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    info.queryCount = PART_COUNT;
    info.pipelineStatistics = statFlags;

    for (uint32_t i = 0; i < Render::FRAME_BUFFER_COUNT; ++i) {
        VK_CHECK(vkCreateQueryPool(context->device, &info, context->HostAllocCallbacks(), &pools[i]));
    }
}

void PipelineStatsQueryPool::Destroy(VkDevice device, const VkAllocationCallbacks* hostAllocCallbacks)
{
    for (uint32_t i = 0; i < Render::FRAME_BUFFER_COUNT; ++i) {
        if (pools[i] != VK_NULL_HANDLE) {
            vkDestroyQueryPool(device, pools[i], hostAllocCallbacks);
            pools[i] = VK_NULL_HANDLE;
        }
    }
}

PipelineStatsResults PipelineStatsQueryPool::Collect(VkDevice device, uint32_t frameIndex)
{
    PipelineStatsResults pipelineStats{};

    constexpr uint32_t ALL_PARTS = (1u << PART_COUNT) - 1u;
    if (partsEnded[frameIndex] != ALL_PARTS) { return pipelineStats; }
    const uint32_t stride = statCount + 1;
    Core::Array<uint64_t, (MAX_STAT_COUNT + 1) * PART_COUNT> raw{};
    vkGetQueryPoolResults(device, pools[frameIndex], 0, PART_COUNT,
                          PART_COUNT * stride * sizeof(uint64_t), raw.Data(),
                          stride * sizeof(uint64_t),
                          VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

    for (uint32_t part = 0; part < PART_COUNT; ++part) {
        const uint64_t* values = raw.Data() + part * stride;
        if (!values[statCount]) { return PipelineStatsResults{}; }
        pipelineStats.fragmentInvocations += values[0];
        pipelineStats.computeInvocations += values[1];
        if (bMeshShaderQueriesEnabled) {
            pipelineStats.meshInvocations += values[2];
        }
    }

    return pipelineStats;
}

void PipelineStatsQueryPool::Begin(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t part)
{
    vkCmdResetQueryPool(cmd, pools[frameIndex], part, 1);
    vkCmdBeginQuery(cmd, pools[frameIndex], part, 0);

    if (part == 0) { partsEnded[frameIndex] = 0; }
    partsRunning[frameIndex] |= 1u << part;
}

void PipelineStatsQueryPool::End(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t part)
{
    if ((partsRunning[frameIndex] & (1u << part)) == 0u) {
        return;
    }
    vkCmdEndQuery(cmd, pools[frameIndex], part);
    partsEnded[frameIndex] |= 1u << part;
    partsRunning[frameIndex] &= ~(1u << part);
}
} // Render
