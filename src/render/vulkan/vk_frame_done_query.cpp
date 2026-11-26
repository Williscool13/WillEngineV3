//
// Created by William on 2026-11-25.
//

#include "vk_frame_done_query.h"

#include <chrono>

#include "vk_context.h"
#include "vk_utils.h"

namespace Render
{
static int64_t SteadyNowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void FrameDoneQuery::Init(const VulkanContext* _context)
{
    context = _context;
    timestampPeriodNs = VulkanContext::deviceInfo.properties.properties.limits.timestampPeriod;
    VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = Render::FRAME_BUFFER_COUNT;
    VK_CHECK(vkCreateQueryPool(context->device, &info, context->HostAllocCallbacks(), &pool));
}

void FrameDoneQuery::Destroy()
{
    if (pool == VK_NULL_HANDLE) { return; }
    vkDestroyQueryPool(context->device, pool, context->HostAllocCallbacks());
    pool = VK_NULL_HANDLE;
}

void FrameDoneQuery::Collect(uint32_t frameIndex)
{
    if (!bSlotWritten[frameIndex]) { return; }
    bSlotWritten[frameIndex] = false;

    uint64_t ticks = 0;
    if (vkGetQueryPoolResults(context->device, pool, frameIndex, 1, sizeof(ticks), &ticks, sizeof(ticks), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) { return; }

    constexpr int64_t RECALIBRATE_US = 1'000'000;
    const int64_t nowUs = SteadyNowUs();
    if (lastCalibrationUs == 0 || nowUs - lastCalibrationUs > RECALIBRATE_US) {
        Calibrate(nowUs);
    }
    const double sinceAnchorNs = static_cast<double>(static_cast<int64_t>(ticks - anchorTicks)) * timestampPeriodNs;
    done.Push(slotRenderFrame[frameIndex], anchorUs + static_cast<int64_t>(sinceAnchorNs / 1000.0));
}

void FrameDoneQuery::Write(VkCommandBuffer cmd, uint32_t frameIndex, uint64_t renderFrame)
{
    vkCmdResetQueryPool(cmd, pool, frameIndex, 1);
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, pool, frameIndex);
    slotRenderFrame[frameIndex] = renderFrame;
    bSlotWritten[frameIndex] = true;
}

void FrameDoneQuery::Calibrate(int64_t nowUs)
{
    constexpr uint32_t ATTEMPTS = 3;
    const VkCalibratedTimestampInfoEXT info{.sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, .timeDomain = VK_TIME_DOMAIN_DEVICE_EXT};
    auto bestWidth = std::chrono::steady_clock::duration::max();
    for (uint32_t i = 0; i < ATTEMPTS; ++i) {
        uint64_t ticks = 0;
        uint64_t maxDeviation = 0;
        const auto before = std::chrono::steady_clock::now();
        if (vkGetCalibratedTimestampsEXT(context->device, 1, &info, &ticks, &maxDeviation) != VK_SUCCESS) { continue; }
        const auto after = std::chrono::steady_clock::now();
        if (after - before >= bestWidth) { continue; }
        bestWidth = after - before;
        anchorTicks = ticks;
        anchorUs = std::chrono::duration_cast<std::chrono::microseconds>((before + (after - before) / 2).time_since_epoch()).count();
    }
    lastCalibrationUs = nowUs;
}
} // Render
