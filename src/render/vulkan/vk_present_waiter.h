//
// Created by William on 2026-11-25.
//

#ifndef WILL_ENGINE_VK_PRESENT_WAITER_H
#define WILL_ENGINE_VK_PRESENT_WAITER_H

#include <atomic>
#include <cstdint>
#include <thread>

#include <volk.h>

#include "core/containers/array.h"
#include "core/containers/span.h"

namespace Render
{
struct VulkanContext;

/** shownUs is steady_clock us when the wait returned. */
struct PresentShownSample
{
    uint64_t presentId{0};
    int64_t shownUs{0};
};

class PresentWaiter
{
public:
    static constexpr uint32_t PENDING_CAPACITY = 64;
    static constexpr uint32_t HISTORY_CAPACITY = 1024;

    void Start(const VulkanContext* context, VkSwapchainKHR swapchain);

    void Stop();

    /** Render thread only. Dropped when PENDING_CAPACITY behind. */
    void OnPresented(uint64_t presentId);

    /**
     * @param out newest samples, oldest first
     * @returns count written
     */
    uint32_t CopyRecent(Core::Span<PresentShownSample> out) const;

private:
    void ThreadMain();

    struct HistorySlot
    {
        std::atomic<uint64_t> presentId{0};
        std::atomic<int64_t> shownUs{0};
    };

    const VulkanContext* context{};
    VkSwapchainKHR swapchain{};
    std::jthread thread;
    std::atomic<bool> bStop{false};
    std::atomic<uint32_t> wake{0};

    Core::Array<uint64_t, PENDING_CAPACITY> pending{};
    std::atomic<uint64_t> pendingHead{0};
    std::atomic<uint64_t> pendingTail{0};

    Core::Array<HistorySlot, HISTORY_CAPACITY> history{};
    std::atomic<uint64_t> historyBegun{0};
    std::atomic<uint64_t> historyWritten{0};
};
} // Render

#endif //WILL_ENGINE_VK_PRESENT_WAITER_H
