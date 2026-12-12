//
// Created by William on 2026-11-25.
//

#include "vk_frame_present_waiter.h"

#include <cassert>
#include <chrono>

#include <tracy/Tracy.hpp>
#include <vulkan/vk_enum_string_helper.h>

#include "vk_context.h"
#include "vk_utils.h"
#include "utils/logging/log.h"

namespace Render
{
void FramePresentWaiter::Start(const VulkanContext* _context, VkSwapchainKHR _swapchain, VsyncGridFeed* _gridFeed)
{
    assert(!thread.joinable());
    context = _context;
    swapchain = _swapchain;
    gridFeed = _gridFeed;
    if (context->presentWaitMode == PresentWaitMode::None) { return; }
    pendingHead.store(0, std::memory_order_relaxed);
    pendingTail.store(0, std::memory_order_relaxed);
    bStop.store(false, std::memory_order_relaxed);
    bFaulted.store(false, std::memory_order_relaxed);
    thread =std::jthread([this] { ThreadMain(); });
}

void FramePresentWaiter::Stop()
{
    if (!thread.joinable()) { return; }
    bStop.store(true, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_all();
    thread.join();
}

void FramePresentWaiter::OnPresented(uint64_t presentId)
{
    if (!thread.joinable()) { return; }
    const uint64_t head = pendingHead.load(std::memory_order_relaxed);
    if (head - pendingTail.load(std::memory_order_acquire) >= PENDING_CAPACITY) { return; }
    pending[head % PENDING_CAPACITY] = presentId;
    pendingHead.store(head + 1, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_one();
}

void FramePresentWaiter::ThreadMain()
{
    tracy::SetThreadName("FramePresentWaiter");
    constexpr uint64_t WAIT_TIMEOUT_NS = 10'000'000;
    int64_t lastDoneUs = 0;

    while (true) {
        // Before the stop check so a concurrent Stop is not slept through
        const uint32_t wakeSeen = wake.load(std::memory_order_acquire);
        if (bStop.load(std::memory_order_acquire)) { break; }
        const uint64_t tail = pendingTail.load(std::memory_order_relaxed);
        if (tail == pendingHead.load(std::memory_order_acquire)) {
            wake.wait(wakeSeen, std::memory_order_acquire);
            continue;
        }

        const uint64_t presentId = pending[tail % PENDING_CAPACITY];
        VkResult result = VK_TIMEOUT;
        while (result == VK_TIMEOUT && !bStop.load(std::memory_order_acquire)) {
            ZoneScopedN("WaitForPresent");
            if (context->presentWaitMode == PresentWaitMode::V2) {
                const VkPresentWait2InfoKHR waitInfo{.sType = VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR, .presentId = presentId, .timeout = WAIT_TIMEOUT_NS};
                result = vkWaitForPresent2KHR(context->device, swapchain, &waitInfo);
            }
            else {
                result = vkWaitForPresentKHR(context->device, swapchain, presentId, WAIT_TIMEOUT_NS);
            }
        }
        const int64_t doneUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        pendingTail.store(tail + 1, std::memory_order_release);

#ifdef WDEBUG
        if (TakeDebugGpuFault(DebugGpuFault::PresentWait)) { result = VK_ERROR_UNKNOWN; }
#endif
        if (result == VK_TIMEOUT) { break; }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            LOG_WARN(Renderer, "Present wait stopped at id {}: {}; rebuilding the swapchain", presentId, string_VkResult(result));
            bFaulted.store(true, std::memory_order_release);
            break;
        }

        presentDone.Push(presentId - 1, doneUs);
        if (gridFeed) { gridFeed->Add(doneUs); }

        if (lastDoneUs != 0) {
            TracyPlot("Present/Complete interval ms", static_cast<double>(doneUs - lastDoneUs) / 1000.0);
        }
        lastDoneUs = doneUs;
    }
}
} // Render
