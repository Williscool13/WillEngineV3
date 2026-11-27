//
// Created by William on 2026-11-27.
//

#ifndef WILL_ENGINE_FRAME_STAGE_BREAKDOWN_H
#define WILL_ENGINE_FRAME_STAGE_BREAKDOWN_H

#include <cstdint>

#include "core/containers/array.h"
#include "core/containers/span.h"
#include "render/frame_stamp_ring.h"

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
    void Capture(const Render::FrameStageStamps& stamps);

    /**
     * @param renderFrame the handoff's render frame
     * @param tickStartUs start of the tick that handed it off
     * @param handoffUs when it was handed to render
     */
    [[nodiscard]] FrameStageTimes Times(uint64_t renderFrame, int64_t tickStartUs, int64_t handoffUs) const;

    /** @returns nullptr until the GPU has finished renderFrame */
    [[nodiscard]] const Render::FrameStamp* GpuDone(uint64_t renderFrame) const { return gpuDone.Find(renderFrame); }

    /** @returns nullptr until renderFrame is shown */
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
