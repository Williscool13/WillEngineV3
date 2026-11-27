//
// Created by William on 2026-11-25.
//

#ifndef WILL_ENGINE_VK_FRAME_SHOWN_WAITER_H
#define WILL_ENGINE_VK_FRAME_SHOWN_WAITER_H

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

/** Counterpart to FrameDoneWaiter: a thread waits on each present in order and stamps when it was shown, feeding the vsync grid fit. */
class FrameShownWaiter
{
public:
    static constexpr uint32_t PENDING_CAPACITY = 64;

    void Start(const VulkanContext* context, VkSwapchainKHR swapchain);

    void Stop();

    /** Render thread only. Dropped when PENDING_CAPACITY behind. */
    void OnPresented(uint64_t presentId);

    /** Render frame (present id - 1) and when its present wait returned. */
    const FrameStampRing& Shown() const { return shown; }

    /** Main thread, from the window's display mode. */
    void SetRefreshHint(double periodUs) { refreshHintUs.store(periodUs, std::memory_order_relaxed); }

    /** Fitted from the shown times; invalid until enough agree, and again after each Start. */
    const VsyncGridPublisher& Grid() const { return grid; }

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
    VsyncGridFitter fitter{};
    VsyncGridPublisher grid{};
    std::atomic<double> refreshHintUs{0.0};
};
} // Render

#endif //WILL_ENGINE_VK_FRAME_SHOWN_WAITER_H
