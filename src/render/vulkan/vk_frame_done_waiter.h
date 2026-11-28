//
// Created by William on 2026-11-25.
//

#ifndef WILL_ENGINE_VK_FRAME_DONE_WAITER_H
#define WILL_ENGINE_VK_FRAME_DONE_WAITER_H

#include <atomic>
#include <cstdint>
#include <thread>

#include <volk.h>

#include "core/containers/array.h"
#include "render/frame_stamp_ring.h"

namespace Render
{
struct VulkanContext;

/** Counterpart to FramePresentWaiter: a thread waits on a timeline semaphore the present submit signals and reads that frame's GPU timestamps, converted to steady_clock us. */
class FrameDoneWaiter
{
public:
    static constexpr uint32_t PENDING_CAPACITY = 64;
    static constexpr uint32_t FRAME_SLOTS = 2 * PENDING_CAPACITY;

    void Init(const VulkanContext* context);

    void Destroy();

    void Start();

    void Stop();

    /** Render thread: the first command of the frame's main command buffer. */
    void RecordBeginTimestamp(VkCommandBuffer cmd, uint64_t renderFrame);

    /** Render thread: the last command of the frame's main command buffer, before the present work that waits on the swapchain image. */
    void RecordRenderedTimestamp(VkCommandBuffer cmd, uint64_t renderFrame);

    /** Render thread: the last command of the frame's final command buffer. */
    void RecordDoneTimestamp(VkCommandBuffer cmd, uint64_t renderFrame);

    /** Render thread: one of the signals of the submit that carries RecordTimestamp. */
    [[nodiscard]] VkSemaphoreSubmitInfo SignalInfo(uint64_t renderFrame) const;

    /** Render thread only, after that submit. Dropped when PENDING_CAPACITY behind. */
    void OnSubmitted(uint64_t renderFrame);

    /**
     * Any thread. A frame whose present submit never happened is covered by any later one finishing; a frame not submitted yet waits for the latest submitted one.
     * @param renderFrame frame to wait for
     * @param timeoutNs how long to wait at most
     * @returns true once the GPU has finished renderFrame, or true at once when nothing was submitted
     */
    bool WaitDone(uint64_t renderFrame, uint64_t timeoutNs) const;

    /** Render frame and when the GPU started it. */
    const FrameStampRing& Begun() const { return begun; }

    /** Render frame and when the GPU finished its main command buffer. */
    const FrameStampRing& Rendered() const { return rendered; }

    /** Render frame and when the GPU finished it, present blit included. */
    const FrameStampRing& Done() const { return done; }

private:
    void ThreadMain();

    void Calibrate(int64_t nowUs);

    [[nodiscard]] int64_t ToSteadyUs(uint64_t ticks) const;

    const VulkanContext* context{};
    VkQueryPool pool{};
    VkSemaphore timeline{};
    double timestampPeriodNs{1.0};
    std::jthread thread;
    std::atomic<bool> bStop{false};
    std::atomic<uint32_t> wake{0};

    Core::Array<uint64_t, PENDING_CAPACITY> pending{};
    std::atomic<uint64_t> pendingHead{0};
    std::atomic<uint64_t> pendingTail{0};
    /** Timeline value of the latest present submit, 0 before the first. */
    std::atomic<uint64_t> submittedValue{0};

    uint64_t anchorTicks{0};
    int64_t anchorUs{0};
    int64_t lastCalibrationUs{0};
    FrameStampRing begun{};
    FrameStampRing rendered{};
    FrameStampRing done{};
};
} // Render

#endif //WILL_ENGINE_VK_FRAME_DONE_WAITER_H
