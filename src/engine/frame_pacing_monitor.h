//
// Created by William on 2026-11-27.
//

#ifndef WILL_ENGINE_FRAME_PACING_MONITOR_H
#define WILL_ENGINE_FRAME_PACING_MONITOR_H

#include <cstdint>

#include "core/containers/inline_vector.h"
#include "engine/frame_cadence.h"
#include "engine/frame_stage_breakdown.h"
#include "render/vsync_grid.h"

namespace Engine
{
/** Judges shown frames once per window against the vsync grid and logs hitches, degraded pacing and recovery with a per-stage breakdown. */
class FramePacingMonitor
{
public:
    /**
     * Engine thread, once per handoff.
     * @param cadence handoff samples, joined for the stage breakdown
     * @param stamps the render stage stamp rings
     * @param grid latest fit; nothing is judged while it is invalid
     * @param refreshesPerFrame the pacing interval; 0 when not vsync paced, such as under a frame limit, where missing refreshes is intended
     * @param nowUs steady_clock us
     */
    void Update(const FrameCadence& cadence, const Render::FrameStageStamps& stamps, const Render::VsyncGrid& grid, uint32_t refreshesPerFrame, int64_t nowUs);

private:
    using StageValues = Core::InlineVector<float, FrameCadence::CAPACITY>;

    struct Hitch
    {
        uint64_t renderFrame{0};
        int64_t refreshes{0};
        int64_t gapUs{0};
    };

    void LogHitches(const FrameCadence& cadence, uint32_t count, const Hitch& worst, double windowS) const;

    void LogDegraded(const FrameCadence& cadence, const char* what, int64_t missed, double windowS, double fps, double displayHz, uint64_t firstFrame, uint64_t lastFrame);

    FrameStageSnapshot snapshot{};
    Core::Array<StageValues, FRAME_STAGE_COUNT> stageValues{};
    int64_t windowStartUs{0};
    uint64_t lastShownFrame{0};
    int64_t lastShownUs{0};
    bool bHasLastShown{false};
    uint32_t generation{0};
    bool bDegraded{false};
    int64_t degradedSinceUs{0};
    uint32_t cleanWindows{0};
    double loggedFps{0.0};
};
} // Engine

#endif //WILL_ENGINE_FRAME_PACING_MONITOR_H
