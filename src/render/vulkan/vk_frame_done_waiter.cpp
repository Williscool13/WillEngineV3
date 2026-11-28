//
// Created by William on 2026-11-25.
//

#include "vk_frame_done_waiter.h"

#include <algorithm>
#include <cassert>
#include <chrono>

#include <tracy/Tracy.hpp>
#include <vulkan/vk_enum_string_helper.h>

#include "vk_context.h"
#include "vk_helpers.h"
#include "vk_utils.h"
#include "utils/logging/log.h"

namespace Render
{
static constexpr uint32_t QUERIES_PER_FRAME = 3;

static int64_t SteadyNowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void FrameDoneWaiter::Init(const VulkanContext* _context)
{
    context = _context;
    timestampPeriodNs = VulkanContext::deviceInfo.properties.properties.limits.timestampPeriod;

    VkQueryPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    poolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    poolInfo.queryCount = FRAME_SLOTS * QUERIES_PER_FRAME;
    VK_CHECK(vkCreateQueryPool(context->device, &poolInfo, context->HostAllocCallbacks(), &pool));

    VkSemaphoreTypeCreateInfo typeInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    typeInfo.initialValue = 0;
    const VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &typeInfo};
    VK_CHECK(vkCreateSemaphore(context->device, &semaphoreInfo, context->HostAllocCallbacks(), &timeline));
}

void FrameDoneWaiter::Destroy()
{
    assert(!thread.joinable());
    if (pool != VK_NULL_HANDLE) {
        vkDestroyQueryPool(context->device, pool, context->HostAllocCallbacks());
        pool = VK_NULL_HANDLE;
    }
    if (timeline != VK_NULL_HANDLE) {
        vkDestroySemaphore(context->device, timeline, context->HostAllocCallbacks());
        timeline = VK_NULL_HANDLE;
    }
}

void FrameDoneWaiter::Start()
{
    assert(!thread.joinable());
    pendingHead.store(0, std::memory_order_relaxed);
    pendingTail.store(0, std::memory_order_relaxed);
    bStop.store(false, std::memory_order_relaxed);
    thread = std::jthread([this] { ThreadMain(); });
}

void FrameDoneWaiter::Stop()
{
    if (!thread.joinable()) { return; }
    bStop.store(true, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_all();
    thread.join();
}

static uint32_t BeginQuery(uint64_t renderFrame)
{
    return static_cast<uint32_t>(renderFrame % FrameDoneWaiter::FRAME_SLOTS) * QUERIES_PER_FRAME;
}

static void WriteTimestamp(VkCommandBuffer cmd, VkQueryPool pool, uint32_t query, VkPipelineStageFlags2 stage)
{
    vkCmdResetQueryPool(cmd, pool, query, 1);
    vkCmdWriteTimestamp2(cmd, stage, pool, query);
}

void FrameDoneWaiter::RecordBeginTimestamp(VkCommandBuffer cmd, uint64_t renderFrame)
{
    WriteTimestamp(cmd, pool, BeginQuery(renderFrame), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
}

void FrameDoneWaiter::RecordRenderedTimestamp(VkCommandBuffer cmd, uint64_t renderFrame)
{
    WriteTimestamp(cmd, pool, BeginQuery(renderFrame) + 1, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
}

void FrameDoneWaiter::RecordDoneTimestamp(VkCommandBuffer cmd, uint64_t renderFrame)
{
    WriteTimestamp(cmd, pool, BeginQuery(renderFrame) + 2, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
}

VkSemaphoreSubmitInfo FrameDoneWaiter::SignalInfo(uint64_t renderFrame) const
{
    return VkHelpers::TimelineSemaphoreSubmitInfo(timeline, renderFrame + 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
}

void FrameDoneWaiter::OnSubmitted(uint64_t renderFrame)
{
    submittedValue.store(renderFrame + 1, std::memory_order_release);
    const uint64_t head = pendingHead.load(std::memory_order_relaxed);
    if (head - pendingTail.load(std::memory_order_acquire) >= PENDING_CAPACITY) { return; }
    pending[head % PENDING_CAPACITY] = renderFrame;
    pendingHead.store(head + 1, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_one();
}

bool FrameDoneWaiter::WaitDone(uint64_t renderFrame, uint64_t timeoutNs) const
{
    const uint64_t value = std::min(renderFrame + 1, submittedValue.load(std::memory_order_acquire));
    if (timeline == VK_NULL_HANDLE || value == 0) { return true; }
    const VkSemaphoreWaitInfo waitInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &timeline, .pValues = &value};
    return vkWaitSemaphores(context->device, &waitInfo, timeoutNs) == VK_SUCCESS;
}

void FrameDoneWaiter::ThreadMain()
{
    tracy::SetThreadName("FrameDoneWaiter");
    constexpr uint64_t WAIT_TIMEOUT_NS = 10'000'000;
    constexpr int64_t RECALIBRATE_US = 1'000'000;

    while (true) {
        const uint32_t wakeSeen = wake.load(std::memory_order_acquire);
        if (bStop.load(std::memory_order_acquire)) { break; }
        const uint64_t tail = pendingTail.load(std::memory_order_relaxed);
        if (tail == pendingHead.load(std::memory_order_acquire)) {
            wake.wait(wakeSeen, std::memory_order_acquire);
            continue;
        }

        const uint64_t renderFrame = pending[tail % PENDING_CAPACITY];
        const uint64_t value = renderFrame + 1;
        VkResult result = VK_TIMEOUT;
        while (result == VK_TIMEOUT && !bStop.load(std::memory_order_acquire)) {
            ZoneScopedN("WaitForFrameDone");
            const VkSemaphoreWaitInfo waitInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &timeline, .pValues = &value};
            result = vkWaitSemaphores(context->device, &waitInfo, WAIT_TIMEOUT_NS);
        }
        pendingTail.store(tail + 1, std::memory_order_release);

        if (result == VK_TIMEOUT) { break; }
        if (result != VK_SUCCESS) {
            LOG_WARN(Renderer, "Frame done wait stopped at frame {}: {}", renderFrame, string_VkResult(result));
            break;
        }

        uint64_t ticks[QUERIES_PER_FRAME]{};
        if (vkGetQueryPoolResults(context->device, pool, BeginQuery(renderFrame), QUERIES_PER_FRAME, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) { continue; }

        const int64_t nowUs = SteadyNowUs();
        if (lastCalibrationUs == 0 || nowUs - lastCalibrationUs > RECALIBRATE_US) {
            Calibrate(nowUs);
        }
        begun.Push(renderFrame, ToSteadyUs(ticks[0]));
        rendered.Push(renderFrame, ToSteadyUs(ticks[1]));
        done.Push(renderFrame, ToSteadyUs(ticks[2]));
    }
}

int64_t FrameDoneWaiter::ToSteadyUs(uint64_t ticks) const
{
    const double sinceAnchorNs = static_cast<double>(static_cast<int64_t>(ticks - anchorTicks)) * timestampPeriodNs;
    return anchorUs + static_cast<int64_t>(sinceAnchorNs / 1000.0);
}

void FrameDoneWaiter::Calibrate(int64_t nowUs)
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
