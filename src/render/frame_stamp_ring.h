//
// Created by William on 2026-11-25.
//

#ifndef WILL_ENGINE_FRAME_STAMP_RING_H
#define WILL_ENGINE_FRAME_STAMP_RING_H

#include <algorithm>
#include <atomic>
#include <cstdint>

#include "core/containers/array.h"
#include "core/containers/span.h"

namespace Render
{
/** us is steady_clock microseconds. */
struct FrameStamp
{
    uint64_t id{0};
    int64_t us{0};
};

/** One writer thread, any number of readers; a reader drops entries overwritten while it copied. */
class FrameStampRing
{
public:
    static constexpr uint32_t CAPACITY = 1024;

    void Push(uint64_t id, int64_t us)
    {
        const uint64_t index = written.load(std::memory_order_relaxed);
        begun.store(index + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        Slot& slot = slots[index % CAPACITY];
        slot.id.store(id, std::memory_order_relaxed);
        slot.us.store(us, std::memory_order_relaxed);
        written.store(index + 1, std::memory_order_release);
    }

    /**
     * @param out newest stamps, oldest first
     * @returns count written
     */
    uint32_t CopyRecent(Core::Span<FrameStamp> out) const
    {
        const uint64_t end = written.load(std::memory_order_acquire);
        const uint64_t count = std::min({end, static_cast<uint64_t>(out.Size()), static_cast<uint64_t>(CAPACITY)});
        const uint64_t first = end - count;
        for (uint64_t i = first; i < end; ++i) {
            const Slot& slot = slots[i % CAPACITY];
            out[i - first] = {slot.id.load(std::memory_order_relaxed), slot.us.load(std::memory_order_relaxed)};
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t started = begun.load(std::memory_order_relaxed);
        const uint64_t firstIntact = started > CAPACITY ? started - CAPACITY : 0;
        const uint64_t torn = firstIntact > first ? std::min(firstIntact - first, count) : 0;
        for (uint64_t i = torn; i < count; ++i) {
            out[i - torn] = out[i];
        }
        return static_cast<uint32_t>(count - torn);
    }

private:
    struct Slot
    {
        std::atomic<uint64_t> id{0};
        std::atomic<int64_t> us{0};
    };

    Core::Array<Slot, CAPACITY> slots{};
    std::atomic<uint64_t> begun{0};
    std::atomic<uint64_t> written{0};
};

/** Where each frame's stage stamps live, all keyed by render frame. */
struct FrameStageStamps
{
    const FrameStampRing* renderPickup{nullptr};
    const FrameStampRing* renderFenceDone{nullptr};
    const FrameStampRing* renderSubmit{nullptr};
    const FrameStampRing* gpuBegin{nullptr};
    const FrameStampRing* gpuRendered{nullptr};
    const FrameStampRing* gpuDone{nullptr};
    const FrameStampRing* presentDone{nullptr};
};
} // Render

#endif //WILL_ENGINE_FRAME_STAMP_RING_H
