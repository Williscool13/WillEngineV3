//
// Created by William on 2026-11-27.
//

#include "frame_pacing_monitor.h"

#include <algorithm>
#include <cmath>

#include "core/containers/inline_string.h"
#include "utils/logging/log.h"

namespace Engine
{
static constexpr int64_t WINDOW_US = 1'000'000;
static constexpr int64_t HITCH_LATE_REFRESHES = 2;
static constexpr double DEGRADED_MISSED_FRACTION = 0.05;
static constexpr uint32_t RECOVER_CLEAN_WINDOWS = 3;
static constexpr double FPS_RELOG_CHANGE = 0.1;

using StageText = Core::InlineString<320>;

static const char* Separator(uint32_t stage)
{
    return stage == 0 ? "" : ", ";
}

static StageText FormatStages(const FrameStageTimes& times)
{
    StageText text{};
    for (uint32_t i = 0; i < FRAME_STAGE_COUNT; ++i) {
        const float ms = times.ms[i];
        text.Append(ms >= 0.0f ? Core::InlineString<48>::Format("%s%s %.1f", Separator(i), FRAME_STAGE_NAMES[i], ms) : Core::InlineString<48>::Format("%s%s -", Separator(i), FRAME_STAGE_NAMES[i]));
    }
    return text;
}

static const FrameCadenceSample* FindSample(const FrameCadence& cadence, uint64_t renderFrame)
{
    for (size_t i = 0; i < cadence.samples.GetSize(); ++i) {
        const FrameCadenceSample& sample = cadence.samples.GetAt(i);
        if (sample.renderFrame == renderFrame) { return &sample; }
    }
    return nullptr;
}

/** p is 0..1, nearest rank; reorders values. */
template<typename Values>
static float Percentile(Values& values, double p)
{
    const size_t rank = std::min(values.Size() - 1, static_cast<size_t>(p * static_cast<double>(values.Size() - 1) + 0.5));
    std::nth_element(values.begin(), values.begin() + rank, values.end());
    return values[rank];
}

void FramePacingMonitor::Update(const FrameCadence& cadence, const Render::FrameStageStamps& stamps, const Render::VsyncGrid& grid, uint32_t refreshesPerFrame, int64_t nowUs)
{
    if (!grid.bValid || refreshesPerFrame == 0 || grid.generation != generation) {
        generation = grid.generation;
        bHasLastShown = false;
        windowStartUs = nowUs;
        return;
    }
    if (nowUs - windowStartUs < WINDOW_US) { return; }
    windowStartUs = nowUs;

    snapshot.Capture(stamps, grid);
    const Core::Span<const Render::FrameStamp> shown = snapshot.ShownStamps();
    if (shown.IsEmpty()) { return; }
    if (!bHasLastShown) {
        lastShownFrame = shown.Back().id;
        lastShownUs = shown.Back().us;
        bHasLastShown = true;
        return;
    }

    const uint64_t firstFrame = lastShownFrame;
    const int64_t firstUs = lastShownUs;
    uint64_t frames = 0;
    int64_t missed = 0;
    uint32_t hitches = 0;
    Hitch worst{};
    for (const Render::FrameStamp& stamp : shown) {
        if (stamp.id <= lastShownFrame) { continue; }
        const int64_t gapUs = stamp.us - lastShownUs;
        const int64_t presents = static_cast<int64_t>(stamp.id - lastShownFrame);
        const int64_t refreshes = std::max<int64_t>(0, std::llround(static_cast<double>(gapUs) / grid.periodUs));
        const int64_t late = std::max<int64_t>(0, refreshes - presents * refreshesPerFrame);
        frames += static_cast<uint64_t>(presents);
        missed += late;
        if (late >= HITCH_LATE_REFRESHES) {
            ++hitches;
            if (refreshes > worst.refreshes) { worst = {stamp.id, refreshes, gapUs}; }
        }
        lastShownFrame = stamp.id;
        lastShownUs = stamp.us;
    }
    const int64_t windowUs = lastShownUs - firstUs;
    if (frames == 0 || windowUs <= 0) { return; }

    const double windowS = static_cast<double>(windowUs) / 1e6;
    const double fps = static_cast<double>(frames) / windowS;
    const double displayHz = 1e6 / grid.periodUs;
    if (hitches > 0) { LogHitches(cadence, hitches, worst, windowS); }

    const double refreshesInWindow = static_cast<double>(windowUs) / grid.periodUs;
    if (static_cast<double>(missed) > refreshesInWindow * DEGRADED_MISSED_FRACTION) {
        cleanWindows = 0;
        if (!bDegraded) {
            bDegraded = true;
            degradedSinceUs = nowUs;
            LogDegraded(cadence, "degraded", missed, windowS, fps, displayHz, firstFrame, lastShownFrame);
        }
        else if (std::abs(fps - loggedFps) > loggedFps * FPS_RELOG_CHANGE) {
            LogDegraded(cadence, "still degraded", missed, windowS, fps, displayHz, firstFrame, lastShownFrame);
        }
    }
    else if (bDegraded && ++cleanWindows >= RECOVER_CLEAN_WINDOWS) {
        bDegraded = false;
        LOG_INFO(Engine, "Frame pacing recovered after {:.1f} s degraded, {:.0f} fps shown (display {:.0f} Hz)", static_cast<double>(nowUs - degradedSinceUs) / 1e6, fps, displayHz);
    }
}

void FramePacingMonitor::LogHitches(const FrameCadence& cadence, uint32_t count, const Hitch& worst, double windowS) const
{
    const FrameCadenceSample* sample = FindSample(cadence, worst.renderFrame);
    const FrameCadenceSample* previous = worst.renderFrame > 0 ? FindSample(cadence, worst.renderFrame - 1) : nullptr;
    const StageText stages = sample ? FormatStages(snapshot.Times(sample->renderFrame, sample->tickStartUs, sample->handoffUs)) : StageText("not recorded");
    const double handoffGapMs = sample && previous ? static_cast<double>(sample->handoffUs - previous->handoffUs) / 1000.0 : -1.0;
    LOG_TRACE(Engine, "Frame pacing hitch: {} frame(s) shown {}+ refreshes late in {:.1f} s; worst, frame {}, came {} refreshes ({:.1f} ms) after the previous, handed off {:.1f} ms after it; its stage ms: {}",
             count, HITCH_LATE_REFRESHES, windowS, worst.renderFrame, worst.refreshes, static_cast<double>(worst.gapUs) / 1000.0, handoffGapMs, stages.c_str());
}

void FramePacingMonitor::LogDegraded(const FrameCadence& cadence, const char* what, int64_t missed, double windowS, double fps, double displayHz, uint64_t firstFrame, uint64_t lastFrame)
{
    loggedFps = fps;
    for (StageValues& values : stageValues) { values.Clear(); }
    for (size_t i = 0; i < cadence.samples.GetSize(); ++i) {
        const FrameCadenceSample& sample = cadence.samples.GetAt(i);
        if (sample.renderFrame <= firstFrame || sample.renderFrame > lastFrame) { continue; }
        const FrameStageTimes times = snapshot.Times(sample.renderFrame, sample.tickStartUs, sample.handoffUs);
        for (uint32_t stage = 0; stage < FRAME_STAGE_COUNT; ++stage) {
            if (times.ms[stage] >= 0.0f) { stageValues[stage].PushBack(times.ms[stage]); }
        }
    }

    StageText text{};
    for (uint32_t stage = 0; stage < FRAME_STAGE_COUNT; ++stage) {
        StageValues& values = stageValues[stage];
        if (values.Size() == 0) {
            text.Append(Core::InlineString<48>::Format("%s%s -", Separator(stage), FRAME_STAGE_NAMES[stage]));
            continue;
        }
        const float p50 = Percentile(values, 0.5);
        const float p95 = Percentile(values, 0.95);
        text.Append(Core::InlineString<48>::Format("%s%s %.1f/%.1f", Separator(stage), FRAME_STAGE_NAMES[stage], p50, p95));
    }
    LOG_INFO(Engine, "Frame pacing {}: {} missed refreshes in {:.1f} s, {:.0f} fps shown (display {:.0f} Hz); stage ms p50/p95: {}", what, missed, windowS, fps, displayHz, text.c_str());
}
} // Engine
