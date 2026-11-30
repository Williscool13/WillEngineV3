//
// Created by William on 2026-11-26.
//

#include "vsync_frame_planner.h"

#include <algorithm>
#include <cmath>

#include "utils/logging/log.h"

namespace Engine
{
static constexpr int64_t MISS_MARGIN_US = 100;
static constexpr double MAX_RAISE_US = 2000.0;
static constexpr double LOWER_RATE = 0.005;
static constexpr double MAX_LOWER_US = 200.0;
static constexpr int64_t QUEUE_WAIT_US = 1000;
static constexpr double MAX_QUEUE_LOWER_US = 1000.0;
static constexpr uint64_t QUEUE_AFTER_MISS_FRAMES = 16;
static constexpr double MIN_LEAD_US = 2000.0;
static constexpr double MAX_LEAD_US = 50000.0;
static constexpr double MAX_LEAD_REFRESHES = 3.0;
static constexpr uint32_t MIN_SAMPLES = 32;
static constexpr uint32_t MAX_SKIP_SLOTS = 4;
static constexpr uint32_t MAX_INTERVAL = 4;
static constexpr int64_t INTERVAL_LOWER_AFTER_US = 2'000'000;
static constexpr int64_t MAX_INTERVAL_LOWER_AFTER_US = 15'000'000;
static constexpr int64_t INTERVAL_TRY_US = 5'000'000;
static constexpr uint32_t INTERVAL_RAISE_MISS_RUNS = 6;
static constexpr int64_t INTERVAL_SETTLE_US = 1'000'000;
static constexpr int64_t INTERVAL_PROBE_US = 2'000'000;
static constexpr int64_t INTERVAL_RETRY_SETTLE_US = 2'000'000;
static constexpr double INTERVAL_RETRY_DROP = 0.9;
static constexpr double NEW_PERIOD_FRACTION = 0.01;
static constexpr double SETTLE_BAND_US = 250.0;
static constexpr int64_t SETTLE_US = 2'000'000;

FramePlan VsyncFramePlanner::Plan(const Render::VsyncGrid& grid, int64_t nowUs, int64_t leadUs)
{
    const bool bResync = !bHasLast || grid.generation != generation;
    const int64_t earliest = static_cast<int64_t>(std::ceil(grid.SlotAt(nowUs + leadUs)));

    FramePlan plan{};
    plan.targetSlot = bResync ? earliest : std::max(earliest, lastTargetSlot + Interval() + skipSlots);
    plan.slots = bResync ? 1u : static_cast<uint32_t>(plan.targetSlot - lastTargetSlot);
    plan.wakeUs = grid.TimeAt(plan.targetSlot) - leadUs;

    if (skipSlots > 0) { lastSkipWakeUs = plan.wakeUs; }
    lastTargetSlot = plan.targetSlot;
    generation = grid.generation;
    bHasLast = true;
    skipSlots = 0;
    return plan;
}

void VsyncFramePlanner::OnHandoff(uint64_t renderFrame, int64_t tickStartUs, int64_t handoffUs)
{
    if (!bHasLast) { return; }
    targets[renderFrame % TARGET_HISTORY] = {renderFrame, lastTargetSlot, tickStartUs, handoffUs, generation, true};
}

template<size_t Capacity>
static int64_t Percentile(const Core::RingBuffer<int64_t, Capacity>& values, uint32_t percent)
{
    const size_t count = values.GetSize();
    Core::Array<int64_t, Capacity> sorted{};
    for (size_t i = 0; i < count; ++i) { sorted[i] = values.GetAt(i); }
    const size_t rank = (count - 1) * percent / 100;
    std::nth_element(sorted.begin(), sorted.begin() + rank, sorted.begin() + count);
    return sorted[rank];
}

template<typename Stamps>
static const Render::FrameStamp* FindStamp(const Stamps& stamps, uint32_t count, uint64_t id)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (stamps[i].id == id) { return &stamps[i]; }
    }
    return nullptr;
}

bool VsyncFramePlanner::LeadController::Add(const Sample& sample, double slackMarginUs, int64_t nowUs)
{
    bool bRealMiss = false;
    const int64_t queueWaitUs = sample.QueueWaitUs();
    if (queueWaitUs > QUEUE_WAIT_US) {
        // Late from queueing, not work: the lead is too long, unless a real miss just backed the queue up
        if (sample.renderFrame > lastRealMissFrame + QUEUE_AFTER_MISS_FRAMES) {
            leadUs -= std::min(static_cast<double>(queueWaitUs), MAX_QUEUE_LOWER_US);
        }
    }
    else {
        const int64_t slackUs = sample.SlackUs();
        slacks.Push(slackUs);
        const double lateUs = static_cast<double>(MISS_MARGIN_US - slackUs);
        if (lateUs > 0.0) {
            bRealMiss = true;
            lastRealMissFrame = sample.renderFrame;
            // Frames started before the last raise were planned with the old lead and would raise it again for the same spike
            if (sample.tickStartUs >= lastRaiseUs) {
                leadUs += std::min(lateUs + slackMarginUs, MAX_RAISE_US);
                lastRaiseUs = nowUs;
            }
        }
        else if (slacks.GetSize() >= MIN_SAMPLES) {
            const double excessUs = static_cast<double>(Percentile(slacks, 1)) - slackMarginUs;
            if (excessUs > 0.0) { leadUs -= std::min(excessUs * LOWER_RATE, MAX_LOWER_US); }
        }
    }
    leadUs = std::clamp(leadUs, MIN_LEAD_US, std::min(MAX_LEAD_US, sample.periodUs * MAX_LEAD_REFRESHES * sample.interval));
    return bRealMiss;
}

void VsyncFramePlanner::IntervalController::Change(uint32_t newInterval, int64_t nowUs)
{
    interval = newInterval;
    changedUs = nowUs;
    slowestStage.Clear();
    missRuns.Clear();
    bLastMissed = false;
}

void VsyncFramePlanner::IntervalController::Add(int64_t slowestStageUs, bool bRealMiss, bool bLeadAtCap, double periodUs, int64_t nowUs)
{
    if (std::abs(periodUs - lastPeriodUs) > lastPeriodUs * NEW_PERIOD_FRACTION) {
        lastPeriodUs = periodUs;
        lowerAfterUs = INTERVAL_LOWER_AFTER_US;
        triedLowerUs = 0;
        failedLowerP50Us = 0;
        Change(minInterval, nowUs);
    }
    if (minInterval != appliedMinInterval) {
        appliedMinInterval = minInterval;
        Change(minInterval, nowUs);
    }
    slowestStage.Push(slowestStageUs);

    const bool bCounted = bRealMiss && nowUs - changedUs >= INTERVAL_SETTLE_US;
    missRuns.Push(bCounted && !bLastMissed);
    bLastMissed = bCounted;

    uint32_t runCount = 0;
    missRuns.ForEach([&runCount](bool bRun) { runCount += bRun ? 1 : 0; });
    const bool bTrying = triedLowerUs != 0 && nowUs - triedLowerUs < INTERVAL_TRY_US;
    const bool bProbeFailed = bTrying && bCounted && nowUs - triedLowerUs < INTERVAL_SETTLE_US + INTERVAL_PROBE_US;
    if (interval < MAX_INTERVAL && (bProbeFailed || (bLeadAtCap && runCount >= INTERVAL_RAISE_MISS_RUNS))) {
        if (bTrying) {
            lowerAfterUs = std::min(lowerAfterUs * 2, MAX_INTERVAL_LOWER_AFTER_US);
            failedLowerP50Us = triedLowerP50Us;
        }
        triedLowerUs = 0;
        Change(interval + 1, nowUs);
        if (bProbeFailed) { LOG_DEBUG(Engine, "Frame pacing interval back to {} vsyncs (missed a vsync trying {})", interval, interval - 1); }
        else { LOG_DEBUG(Engine, "Frame pacing interval raised to {} vsyncs ({} runs of misses in the last {} frames)", interval, runCount, MISS_WINDOW); }
        return;
    }
    if (triedLowerUs != 0 && !bTrying) {
        triedLowerUs = 0;
        lowerAfterUs = INTERVAL_LOWER_AFTER_US;
        failedLowerP50Us = 0;
    }
    if (interval <= minInterval || slowestStage.GetSize() < MIN_SAMPLES) { return; }
    const int64_t p50 = Percentile(slowestStage, 50);
    if (static_cast<double>(p50) > (interval - 1) * periodUs) { return; }
    const int64_t sinceChangeUs = nowUs - changedUs;
    const bool bCheaper = failedLowerP50Us > 0 && sinceChangeUs >= INTERVAL_RETRY_SETTLE_US && static_cast<double>(p50) < INTERVAL_RETRY_DROP * static_cast<double>(failedLowerP50Us);
    if (sinceChangeUs < lowerAfterUs && !bCheaper) { return; }
    if (bCheaper) { lowerAfterUs = INTERVAL_LOWER_AFTER_US; }
    triedLowerUs = nowUs;
    triedLowerP50Us = p50;
    Change(interval - 1, nowUs);
    LOG_DEBUG(Engine, "Frame pacing interval lowered to {} vsyncs (slowest stage p50 {:.2f} ms)", interval, static_cast<double>(p50) / 1000.0);
}

void VsyncFramePlanner::SettleLog::Add(int64_t tickToGpuDoneUs, const LeadController& lead, int64_t nowUs)
{
    tickToGpuDone.Push(tickToGpuDoneUs);
    if (std::abs(lead.leadUs - leadUs) > SETTLE_BAND_US) {
        leadUs = lead.leadUs;
        sinceUs = nowUs;
        bLogged = false;
        return;
    }
    if (bLogged || tickToGpuDone.GetSize() < MIN_SAMPLES || lead.slacks.GetSize() < MIN_SAMPLES || nowUs - sinceUs < SETTLE_US) { return; }
    bLogged = true;
    LOG_DEBUG(Engine, "Frame pacing lead settled at {:.2f} ms (tick start to GPU done p50 {:.2f}, p99 {:.2f} ms; vsync slack p1 {:.2f} ms)", lead.leadUs / 1000.0,
             static_cast<double>(Percentile(tickToGpuDone, 50)) / 1000.0, static_cast<double>(Percentile(tickToGpuDone, 99)) / 1000.0, static_cast<double>(Percentile(lead.slacks, 1)) / 1000.0);
}

uint32_t VsyncFramePlanner::Update(const Render::VsyncGrid& grid, const Render::FrameStageStamps& stamps, double slackMarginUs, FrameMiss& worst)
{
    Core::Array<Render::FrameStamp, TARGET_HISTORY> done{};
    Core::Array<Render::FrameStamp, TARGET_HISTORY> rendered{};
    Core::Array<Render::FrameStamp, TARGET_HISTORY> pickup{};
    Core::Array<Render::FrameStamp, TARGET_HISTORY> fenceDone{};
    Core::Array<Render::FrameStamp, TARGET_HISTORY> submit{};
    Core::Array<Render::FrameStamp, TARGET_HISTORY> gpuBegin{};
    const uint32_t doneCount = stamps.gpuDone->CopyRecent(done);
    const uint32_t renderedCount = stamps.gpuRendered->CopyRecent(rendered);
    const uint32_t pickupCount = stamps.renderPickup->CopyRecent(pickup);
    const uint32_t fenceDoneCount = stamps.renderFenceDone->CopyRecent(fenceDone);
    const uint32_t submitCount = stamps.renderSubmit->CopyRecent(submit);
    const uint32_t gpuBeginCount = stamps.gpuBegin->CopyRecent(gpuBegin);

    uint32_t misses = 0;
    for (uint32_t i = 0; i < doneCount; ++i) {
        const Render::FrameStamp& frameDone = done[i];
        if (frameDone.id < nextCheckFrame) { continue; }
        nextCheckFrame = frameDone.id + 1;

        const Target& target = targets[frameDone.id % TARGET_HISTORY];
        if (!target.bSet || target.renderFrame != frameDone.id || target.generation != grid.generation) { continue; }
        const Render::FrameStamp* frameRendered = FindStamp(rendered, renderedCount, frameDone.id);
        const Render::FrameStamp* framePickup = FindStamp(pickup, pickupCount, frameDone.id);

        Sample sample{};
        sample.renderFrame = frameDone.id;
        sample.periodUs = grid.periodUs;
        sample.interval = Interval();
        sample.tickStartUs = target.tickStartUs;
        sample.handoffUs = target.handoffUs;
        sample.renderPickupUs = framePickup ? framePickup->us : 0;
        sample.gpuRenderedUs = frameRendered ? frameRendered->us : 0;
        sample.gpuDoneUs = frameDone.us;
        sample.targetVsyncUs = grid.TimeAt(target.slot);
        const bool bRealMiss = lead.Add(sample, slackMarginUs, frameDone.us);
        const bool bLeadAtCap = lead.leadUs >= std::min(MAX_LEAD_US, grid.periodUs * MAX_LEAD_REFRESHES * Interval()) - 1.0;

        const Render::FrameStamp* frameFenceDone = FindStamp(fenceDone, fenceDoneCount, frameDone.id);
        const Render::FrameStamp* frameSubmit = FindStamp(submit, submitCount, frameDone.id);
        const Render::FrameStamp* frameGpuBegin = FindStamp(gpuBegin, gpuBeginCount, frameDone.id);
        int64_t slowestStageUs = target.handoffUs - target.tickStartUs;
        if (frameFenceDone && frameSubmit) { slowestStageUs = std::max(slowestStageUs, frameSubmit->us - frameFenceDone->us); }
        if (frameGpuBegin && frameRendered) { slowestStageUs = std::max(slowestStageUs, frameRendered->us - frameGpuBegin->us); }
        if (intervalOverride == 0) { tickInterval.Add(slowestStageUs, bRealMiss, bLeadAtCap, grid.periodUs, frameDone.us); }
        settle.Add(sample.TickToGpuDoneUs(), lead, frameDone.us);

        const int64_t lateUs = MISS_MARGIN_US - sample.SlackUs();
        if (lateUs <= 0) { continue; }
        ++misses;
        worst = {frameDone.id, lateUs};
        // Only skipping drains the queue: FIFO latest ready keeps queued frames under independent flip. Frames started before the last skip sit behind the same queue
        if (target.tickStartUs >= lastSkipWakeUs) {
            const auto queued = static_cast<uint32_t>(std::max<int64_t>(1, std::llround(static_cast<double>(lateUs) / grid.periodUs)));
            // A frame less than an interval late leaves nothing queued for the next target
            const uint32_t skip = std::min(queued, MAX_SKIP_SLOTS) / Interval() * Interval();
            skipSlots = std::max(skipSlots, skip);
        }
    }
    return misses;
}
} // Engine
