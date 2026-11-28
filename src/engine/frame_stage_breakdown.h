//
// Created by William on 2026-11-27.
//

#ifndef WILL_ENGINE_FRAME_STAGE_BREAKDOWN_H
#define WILL_ENGINE_FRAME_STAGE_BREAKDOWN_H

#include <cstdint>

#include "core/containers/array.h"
#include "core/containers/span.h"
#include "render/frame_stamp_ring.h"
#include "render/vsync_grid.h"

namespace Engine
{
enum class FrameStage : uint8_t
{
    Game,
    RenderPickup,
    RenderFence,
    RenderCpu,
    GpuQueue,
    Gpu,
    SwapchainWait,
    Present,
    Count,
};

inline constexpr uint32_t FRAME_STAGE_COUNT = static_cast<uint32_t>(FrameStage::Count);

inline constexpr Core::Array<const char*, FRAME_STAGE_COUNT> FRAME_STAGE_NAMES{"game", "renderPickup", "renderFence", "renderCpu", "gpuQueue", "gpu", "swapchainWait", "present"};

/** Milliseconds per stage, -1 where a stamp is missing; the stages sum to tick start -> shown. */
struct FrameStageTimes
{
    Core::Array<float, FRAME_STAGE_COUNT> ms{};

    [[nodiscard]] float operator[](FrameStage stage) const { return ms[static_cast<uint32_t>(stage)]; }
};

/** A copy of every stage stamp ring, so a frame's stages can be joined by render frame. */
class FrameStageSnapshot
{
public:
    /**
     * @param stamps the render stage stamp rings
     * @param grid latest fit; with a vblank source, shown times are computed from GPU done
     */
    void Capture(const Render::FrameStageStamps& stamps, const Render::VsyncGrid& grid);

    /**
     * @param renderFrame the handoff's render frame
     * @param tickStartUs start of the tick that handed it off
     * @param handoffUs when it was handed to render
     */
    [[nodiscard]] FrameStageTimes Times(uint64_t renderFrame, int64_t tickStartUs, int64_t handoffUs) const;

    /**
     * @param renderFrame
     * @returns nullptr until the GPU has finished renderFrame
     */
    [[nodiscard]] const Render::FrameStamp* GpuDone(uint64_t renderFrame) const { return gpuDone.Find(renderFrame); }

    /**
     * @param renderFrame
     * @returns nullptr until renderFrame is shown
     */
    [[nodiscard]] const Render::FrameStamp* Shown(uint64_t renderFrame) const { return shown.Find(renderFrame); }

    /** Oldest first. */
    [[nodiscard]] Core::Span<const Render::FrameStamp> ShownStamps() const { return {shown.stamps.Data(), shown.count}; }

private:
    struct RingCopy
    {
        void Capture(const Render::FrameStampRing* ring);

        [[nodiscard]] const Render::FrameStamp* Find(uint64_t id) const;

        Core::Array<Render::FrameStamp, Render::FrameStampRing::CAPACITY> stamps{};
        uint32_t count{0};
    };

    /**
     * Each frame shows at the first vblank after its GPU done. When the frame before it was due at the same vblank, FIFO queues this one a vblank later, while FIFO latest
     * ready shows this one and drops that one, which gets no shown time. Frames from before the grid began are left out.
     * @param grid
     */
    void ComputeShown(const Render::VsyncGrid& grid);

    RingCopy renderPickup{};
    RingCopy renderFenceDone{};
    RingCopy renderSubmit{};
    RingCopy gpuBegin{};
    RingCopy gpuRendered{};
    RingCopy gpuDone{};
    RingCopy shown{};
};
} // Engine

#endif //WILL_ENGINE_FRAME_STAGE_BREAKDOWN_H
