//
// Created by William on 2026-11-25.
//

#include "vk_present_waiter.h"

#include <algorithm>
#include <cassert>
#include <chrono>

#include <tracy/Tracy.hpp>
#include <vulkan/vk_enum_string_helper.h>

#include "vk_context.h"
#include "utils/logging/log.h"

namespace Render
{
void PresentWaiter::Start(const VulkanContext* _context, VkSwapchainKHR _swapchain)
{
    assert(!thread.joinable());
    context = _context;
    swapchain = _swapchain;
    pendingHead.store(0, std::memory_order_relaxed);
    pendingTail.store(0, std::memory_order_relaxed);
    bStop.store(false, std::memory_order_relaxed);
    thread = std::jthread([this] { ThreadMain(); });
}

void PresentWaiter::Stop()
{
    if (!thread.joinable()) { return; }
    bStop.store(true, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_all();
    thread.join();
}

void PresentWaiter::OnPresented(uint64_t presentId)
{
    const uint64_t head = pendingHead.load(std::memory_order_relaxed);
    if (head - pendingTail.load(std::memory_order_acquire) >= PENDING_CAPACITY) { return; }
    pending[head % PENDING_CAPACITY] = presentId;
    pendingHead.store(head + 1, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_one();
}

uint32_t PresentWaiter::CopyRecent(Core::Span<PresentShownSample> out) const
{
    const uint64_t written = historyWritten.load(std::memory_order_acquire);
    const uint64_t count = std::min({written, static_cast<uint64_t>(out.Size()), static_cast<uint64_t>(HISTORY_CAPACITY)});
    const uint64_t first = written - count;
    for (uint64_t i = first; i < written; ++i) {
        const HistorySlot& slot = history[i % HISTORY_CAPACITY];
        out[i - first] = {slot.presentId.load(std::memory_order_relaxed), slot.shownUs.load(std::memory_order_relaxed)};
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t begun = historyBegun.load(std::memory_order_relaxed);
    const uint64_t firstIntact = begun > HISTORY_CAPACITY ? begun - HISTORY_CAPACITY : 0;
    const uint64_t torn = firstIntact > first ? std::min(firstIntact - first, count) : 0;
    for (uint64_t i = torn; i < count; ++i) {
        out[i - torn] = out[i];
    }
    return static_cast<uint32_t>(count - torn);
}

void PresentWaiter::ThreadMain()
{
    tracy::SetThreadName("PresentWaiter");
    constexpr uint64_t WAIT_TIMEOUT_NS = 10'000'000;
    int64_t lastShownUs = 0;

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
        const int64_t shownUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        pendingTail.store(tail + 1, std::memory_order_release);

        if (result == VK_TIMEOUT) { break; }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            LOG_WARN(Renderer, "Present wait stopped at id {}: {}", presentId, string_VkResult(result));
            break;
        }

        const uint64_t index = historyWritten.load(std::memory_order_relaxed);
        historyBegun.store(index + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        HistorySlot& slot = history[index % HISTORY_CAPACITY];
        slot.presentId.store(presentId, std::memory_order_relaxed);
        slot.shownUs.store(shownUs, std::memory_order_relaxed);
        historyWritten.store(index + 1, std::memory_order_release);

        if (lastShownUs != 0) {
            TracyPlot("Present/Shown interval ms", static_cast<double>(shownUs - lastShownUs) / 1000.0);
        }
        lastShownUs = shownUs;
    }
}
} // Render
