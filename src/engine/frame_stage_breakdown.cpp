//
// Created by William on 2026-11-27.
//

#include "frame_stage_breakdown.h"

#include <algorithm>
#include <cmath>

namespace Engine
{
void FrameStageSnapshot::RingCopy::Capture(const Render::FrameStampRing* ring)
{
    count = ring->CopyRecent(stamps);
}

const Render::FrameStamp* FrameStageSnapshot::RingCopy::Find(uint64_t id) const
{
    const Render::FrameStamp* begin = stamps.Data();
    const Render::FrameStamp* end = begin + count;
    const Render::FrameStamp* it = std::lower_bound(begin, end, id, [](const Render::FrameStamp& s, uint64_t v) { return s.id < v; });
    return it != end && it->id == id ? it : nullptr;
}

void FrameStageSnapshot::Capture(const Render::FrameStageStamps& stamps, const Render::VsyncGrid& grid)
{
    renderPickup.Capture(stamps.renderPickup);
    renderFenceDone.Capture(stamps.renderFenceDone);
    renderSubmit.Capture(stamps.renderSubmit);
    gpuBegin.Capture(stamps.gpuBegin);
    gpuRendered.Capture(stamps.gpuRendered);
    gpuDone.Capture(stamps.gpuDone);
    if (grid.bValid && grid.source == Render::VsyncGridSource::Vblank) { ComputeShown(grid); }
    else { shown.Capture(stamps.presentDone); }
}

void FrameStageSnapshot::ComputeShown(const Render::VsyncGrid& grid)
{
    shown.count = 0;
    bool bHasPrevious = false;
    uint64_t previousId = 0;
    int64_t previousSlot = 0;
    for (uint32_t i = 0; i < gpuDone.count; ++i) {
        const Render::FrameStamp& done = gpuDone.stamps[i];
        if (done.us < grid.generationStartUs) { continue; }
        int64_t slot = static_cast<int64_t>(std::ceil(grid.SlotAt(done.us)));
        const bool bFollows = bHasPrevious && previousId + 1 == done.id;
        if (bFollows && slot <= previousSlot) {
            if (grid.bDropsStaleFrames) {
                --shown.count;
                slot = previousSlot;
            }
            else {
                slot = previousSlot + 1;
            }
        }
        shown.stamps[shown.count++] = {done.id, grid.TimeAt(slot)};
        bHasPrevious = true;
        previousId = done.id;
        previousSlot = slot;
    }
}

FrameStageTimes FrameStageSnapshot::Times(uint64_t renderFrame, int64_t tickStartUs, int64_t handoffUs) const
{
    const Render::FrameStamp* pickup = renderPickup.Find(renderFrame);
    const Render::FrameStamp* fenceDone = renderFenceDone.Find(renderFrame);
    const Render::FrameStamp* submit = renderSubmit.Find(renderFrame);
    const Render::FrameStamp* begin = gpuBegin.Find(renderFrame);
    const Render::FrameStamp* rendered = gpuRendered.Find(renderFrame);
    const Render::FrameStamp* done = gpuDone.Find(renderFrame);
    const Render::FrameStamp* shownStamp = shown.Find(renderFrame);

    const auto between = [](const int64_t* fromUs, const int64_t* toUs) {
        return fromUs && toUs ? std::max(static_cast<float>(*toUs - *fromUs) / 1000.0f, 0.0f) : -1.0f;
    };
    const auto at = [](const Render::FrameStamp* stamp) { return stamp ? &stamp->us : nullptr; };

    FrameStageTimes times{};
    times.ms[static_cast<uint32_t>(FrameStage::Game)] = between(&tickStartUs, &handoffUs);
    times.ms[static_cast<uint32_t>(FrameStage::RenderPickup)] = between(&handoffUs, at(pickup));
    times.ms[static_cast<uint32_t>(FrameStage::RenderFence)] = between(at(pickup), at(fenceDone));
    times.ms[static_cast<uint32_t>(FrameStage::RenderCpu)] = between(at(fenceDone), at(submit));
    times.ms[static_cast<uint32_t>(FrameStage::GpuQueue)] = between(at(submit), at(begin));
    times.ms[static_cast<uint32_t>(FrameStage::Gpu)] = between(at(begin), at(rendered));
    times.ms[static_cast<uint32_t>(FrameStage::SwapchainWait)] = between(at(rendered), at(done));
    times.ms[static_cast<uint32_t>(FrameStage::Present)] = between(at(done), at(shownStamp));
    return times;
}
} // Engine
