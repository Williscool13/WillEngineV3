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
#include "render/frame_stamp_ring.h"

namespace Render
{
struct VulkanContext;

class PresentWaiter
{
public:
    static constexpr uint32_t PENDING_CAPACITY = 64;

    void Start(const VulkanContext* context, VkSwapchainKHR swapchain);

    void Stop();

    /** Render thread only. Dropped when PENDING_CAPACITY behind. */
    void OnPresented(uint64_t presentId);

    /** Present id and when its wait returned. */
    const FrameStampRing& Shown() const { return shown; }

private:
    void ThreadMain();

    const VulkanContext* context{};
    VkSwapchainKHR swapchain{};
    std::jthread thread;
    std::atomic<bool> bStop{false};
    std::atomic<uint32_t> wake{0};

    Core::Array<uint64_t, PENDING_CAPACITY> pending{};
    std::atomic<uint64_t> pendingHead{0};
    std::atomic<uint64_t> pendingTail{0};

    FrameStampRing shown{};
};
} // Render

#endif //WILL_ENGINE_VK_PRESENT_WAITER_H
