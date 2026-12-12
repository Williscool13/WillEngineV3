//
// Created by William on 2026-11-25.
//

#ifndef WILL_ENGINE_VK_FRAME_PRESENT_WAITER_H
#define WILL_ENGINE_VK_FRAME_PRESENT_WAITER_H

#include <atomic>
#include <cstdint>
#include <thread>

#include <volk.h>

#include "core/containers/array.h"
#include "render/frame_stamp_ring.h"
#include "render/vsync_grid.h"

namespace Render
{
struct VulkanContext;

/** Counterpart to FrameDoneWaiter: a thread stamps when each present completes. On some drivers that is an older image's release, on another monitor's clock. */
class FramePresentWaiter
{
public:
    static constexpr uint32_t PENDING_CAPACITY = 64;

    /**
     * @param context device the swapchain belongs to
     * @param swapchain presents to wait on
     * @param gridFeed fed with the complete times when the monitor's vblank is unavailable, otherwise null
     */
    void Start(const VulkanContext* context, VkSwapchainKHR swapchain, VsyncGridFeed* gridFeed);

    void Stop();

    /**
     * Render thread only. Dropped when PENDING_CAPACITY behind.
     * @param presentId
     */
    void OnPresented(uint64_t presentId);

    /** Render frame (present id - 1) and when its present wait returned. */
    const FrameStampRing& PresentDone() const { return presentDone; }

    bool TakeFault() { return bFaulted.exchange(false, std::memory_order_acq_rel); }

private:
    void ThreadMain();

    const VulkanContext* context{};
    VkSwapchainKHR swapchain{};
    VsyncGridFeed* gridFeed{};
    std::jthread thread;
    std::atomic<bool> bStop{false};
    std::atomic<bool> bFaulted{false};
    std::atomic<uint32_t> wake{0};

    Core::Array<uint64_t, PENDING_CAPACITY> pending{};
    std::atomic<uint64_t> pendingHead{0};
    std::atomic<uint64_t> pendingTail{0};

    FrameStampRing presentDone{};
};
} // Render

#endif //WILL_ENGINE_VK_FRAME_PRESENT_WAITER_H
