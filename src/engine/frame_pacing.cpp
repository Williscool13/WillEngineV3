//
// Created by William on 2026-11-28.
//

#include "frame_pacing.h"

#include <algorithm>
#include <cmath>
#include <thread>

#include <tracy/Tracy.hpp>

#include "core/containers/inline_vector.h"
#include "engine/frame_stage_breakdown.h"
#include "engine/include/engine_context.h"
#include "physics/physics_config.h"
#include "platform/thread_utils.h"
#include "render/render_thread.h"
#include "render/interface/frame_sync.h"
#include "utils/logging/log.h"

namespace Engine
{
static constexpr double SLACK_MARGIN_US = 1000.0;
/** FPS cap when vblank source is down. */
static constexpr int32_t SOURCE_DOWN_FRAME_LIMIT = 15;
static constexpr uint32_t FRAMES_IN_FLIGHT_MIN_SAMPLES = 32;
static constexpr double DEEPEN_SPACINGS = 2.0;
static constexpr double SHALLOW_SPACINGS = 1.8;
static constexpr double VRR_CAP_FRACTION = 0.97;

static int64_t SteadyNowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

template<size_t Capacity>
static int64_t RingPercentile(const Core::RingBuffer<int64_t, Capacity>& values, uint32_t percent)
{
    const size_t count = values.GetSize();
    Core::Array<int64_t, Capacity> sorted{};
    for (size_t i = 0; i < count; ++i) { sorted[i] = values.GetAt(i); }
    const size_t rank = (count - 1) * percent / 100;
    std::nth_element(sorted.begin(), sorted.begin() + rank, sorted.begin() + count);
    return sorted[rank];
}

template<typename Stamps>
static const Render::FrameStamp* FindFrameStamp(const Stamps& stamps, uint32_t count, uint64_t id)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (stamps[i].id == id) { return &stamps[i]; }
    }
    return nullptr;
}

uint64_t FramesInFlightController::Update(const FrameCadence& cadence, const Render::FrameStageStamps& stamps, double targetSpacingUs)
{
    constexpr uint32_t RECENT = 16;
    Core::Array<Render::FrameStamp, RECENT> fenceDone{};
    Core::Array<Render::FrameStamp, RECENT> submit{};
    Core::Array<Render::FrameStamp, RECENT> gpuBegin{};
    Core::Array<Render::FrameStamp, RECENT> gpuRendered{};
    const uint32_t fenceDoneCount = stamps.renderFenceDone->CopyRecent(fenceDone);
    const uint32_t submitCount = stamps.renderSubmit->CopyRecent(submit);
    const uint32_t gpuBeginCount = stamps.gpuBegin->CopyRecent(gpuBegin);
    const uint32_t renderedCount = stamps.gpuRendered->CopyRecent(gpuRendered);

    for (uint32_t i = 0; i < renderedCount; ++i) {
        const Render::FrameStamp& rendered = gpuRendered[i];
        if (rendered.id < nextCheckFrame) { continue; }
        nextCheckFrame = rendered.id + 1;

        const Render::FrameStamp* frameFenceDone = FindFrameStamp(fenceDone, fenceDoneCount, rendered.id);
        const Render::FrameStamp* frameSubmit = FindFrameStamp(submit, submitCount, rendered.id);
        const Render::FrameStamp* frameGpuBegin = FindFrameStamp(gpuBegin, gpuBeginCount, rendered.id);
        const FrameCadenceSample* handoff = nullptr;
        for (size_t s = cadence.samples.GetSize(); s > 0 && cadence.samples.GetSize() - s < RECENT; --s) {
            const FrameCadenceSample& sample = cadence.samples.GetAt(s - 1);
            if (sample.renderFrame == rendered.id) {
                handoff = &sample;
                break;
            }
        }
        if (!frameFenceDone || !frameSubmit || !frameGpuBegin || !handoff) { continue; }

        const int64_t frameGpuUs = rendered.us - frameGpuBegin->us;
        gpuUs.Push(frameGpuUs);
        stageSumUs.Push(handoff->handoffUs - handoff->tickStartUs + frameSubmit->us - frameFenceDone->us + frameGpuUs);
    }
    if (stageSumUs.GetSize() < FRAMES_IN_FLIGHT_MIN_SAMPLES) { return framesInFlight; }

    // Ticks cannot come faster than the GPU finishes them
    const double spacingUs = std::max(targetSpacingUs, static_cast<double>(RingPercentile(gpuUs, 50)));
    const auto sumUs = static_cast<double>(RingPercentile(stageSumUs, 95));
    if (framesInFlight == 2 && sumUs > DEEPEN_SPACINGS * spacingUs) {
        framesInFlight = 3;
        LOG_DEBUG(Engine, "Frame pacing: 3 frames in flight (game + render CPU + GPU p95 {:.2f} ms, spacing {:.2f} ms)", sumUs / 1000.0, spacingUs / 1000.0);
    }
    else if (framesInFlight == 3 && sumUs < SHALLOW_SPACINGS * spacingUs) {
        framesInFlight = 2;
        LOG_DEBUG(Engine, "Frame pacing: 2 frames in flight (game + render CPU + GPU p95 {:.2f} ms, spacing {:.2f} ms)", sumUs / 1000.0, spacingUs / 1000.0);
    }
    return framesInFlight;
}

void FramePacing::Init(const EngineContext* context_, Render::RenderThread* renderThread_, Render::FrameSync* frameSync_)
{
    context = context_;
    renderThread = renderThread_;
    frameSync = frameSync_;
    nextFrameTime = std::chrono::steady_clock::now();
}

bool FramePacing::UsesVsyncTicks(const Render::VsyncGrid& grid, int32_t frameLimit, bool bSnapFrameLimit)
{
    return grid.bValid && (frameLimit <= 0 || bSnapFrameLimit || static_cast<double>(frameLimit) * grid.periodUs >= 1e6);
}

static uint32_t FrameLimitInterval(const Render::VsyncGrid& grid, int32_t frameLimit)
{
    if (frameLimit <= 0 || grid.periodUs <= 0.0) { return 1; }
    // A measured period a hair under nominal must not turn 60 on 180 Hz into every 4 vsyncs
    const double refreshesPerFrame = 1e6 / (static_cast<double>(frameLimit) * grid.periodUs);
    return std::max(1u, static_cast<uint32_t>(std::ceil(refreshesPerFrame - 0.01)));
}

static int32_t VrrFrameLimit(double refreshPeriodUs, int32_t frameLimit)
{
    if (refreshPeriodUs <= 0.0) { return frameLimit; }
    const auto cap = static_cast<int32_t>(1e6 / refreshPeriodUs * VRR_CAP_FRACTION);
    return frameLimit > 0 ? std::min(frameLimit, cap) : cap;
}

TickStart FramePacing::BeginTick(const TickInputs& inputs)
{
    const Render::VsyncGrid vsyncGrid = context->vsyncGrid->Read();
    const bool bVsyncTicks = inputs.bVsync && !inputs.bVrr && UsesVsyncTicks(vsyncGrid, inputs.frameLimit, inputs.bSnapFrameLimit);
    planner.SetIntervalOverride(inputs.fixedInterval);
    planner.SetMinInterval(bVsyncTicks && inputs.bSnapFrameLimit ? FrameLimitInterval(vsyncGrid, inputs.frameLimit) : 1);
    TickStart tick{.bVsyncTicks = bVsyncTicks};

    // 1. Hand out ticks an earlier call already decided
    if (TakePendingTick(tick)) { return FinishTick(tick, vsyncGrid, pendingTickSlots); }

    // 2. Wait for the next tick
    uint32_t slots = 1;
    if (bVsyncTicks) { slots = WaitForVsyncTick(vsyncGrid, inputs, tick); }
    else if (vsyncGrid.bSourceDown) {
        TickInputs downInputs = inputs;
        downInputs.frameLimit = inputs.frameLimit > 0 ? std::min(inputs.frameLimit, SOURCE_DOWN_FRAME_LIMIT) : SOURCE_DOWN_FRAME_LIMIT;
        WaitForUnpacedTick(downInputs, tick);
    }
    else if (inputs.bVrr) {
        TickInputs vrrInputs = inputs;
        vrrInputs.frameLimit = VrrFrameLimit(renderThread->DisplayRefreshPeriodUs(), inputs.frameLimit);
        WaitForUnpacedTick(vrrInputs, tick);
    }
    else { WaitForUnpacedTick(inputs, tick); }

    // 3. A wake that covers several intervals is split into catch-up ticks, handed out by the next calls
    const uint32_t interval = planner.Interval();
    if (bVsyncTicks && slots >= 2 * interval) {
        const uint32_t ticks = slots / interval;
        QueuePendingTicks(ticks, tick);
        pendingTickSlots = interval;
        slots -= (ticks - 1) * interval;
    }
    return FinishTick(tick, vsyncGrid, slots);
}

void FramePacing::OnHandoff(const TickStart& tick, float contentDtMs, uint64_t frameCount, const glm::vec3& cameraPos, const glm::vec3& cameraForward)
{
    const int64_t handoffUs = SteadyNowUs();
    FrameCadenceSample sample{};
    sample.tickStartUs = tick.tickStartUs;
    sample.handoffUs = handoffUs;
    sample.renderFrame = context->currentRenderFrame;
    sample.contentDtMs = contentDtMs;
    sample.gameWaitMs = gameWaitMs;
    sample.ticks = frameCount > cadence.lastFrameCount ? static_cast<uint32_t>(frameCount - cadence.lastFrameCount) : 0u;
    sample.cameraPos = cameraPos;
    sample.cameraForward = cameraForward;
    cadence.samples.Push(sample);
    cadence.lastFrameCount = std::max(cadence.lastFrameCount, frameCount);

    if (tick.bVsyncTicks) { planner.OnHandoff(context->currentRenderFrame, tick.tickStartUs, handoffUs); }
    monitor.Update(cadence, context->frameStageStamps, context->vsyncGrid->Read(), tick.bVsyncTicks ? planner.Interval() : 0, handoffUs);
}

template<typename Values>
static float Percentile(Values& values, double p)
{
    if (values.IsEmpty()) { return -1.0f; }
    const size_t rank = std::min(values.Size() - 1, static_cast<size_t>(p * static_cast<double>(values.Size() - 1) + 0.5));
    std::nth_element(values.begin(), values.begin() + rank, values.end());
    return values[rank];
}

PacingSummary FramePacing::Summarize(float fixedLeadMs) const
{
    using Values = Core::InlineVector<float, FrameCadence::CAPACITY>;
    constexpr int64_t WINDOW_US = 1'000'000;

    PacingSummary summary{};
    summary.grid = context->vsyncGrid->Read();
    summary.leadMs = static_cast<double>(planner.LeadInUseUs(fixedLeadMs)) / 1000.0;
    summary.interval = planner.Interval();
    const size_t count = cadence.samples.GetSize();
    if (count == 0) { return summary; }

    FrameStageSnapshot snapshot{};
    snapshot.Capture(context->frameStageStamps, summary.grid);
    const int64_t newestUs = cadence.samples.GetAt(count - 1).handoffUs;
    Values tickToGpuDone{};
    Values tickToShown{};
    Core::Array<Values, FRAME_STAGE_COUNT> stages{};
    const Render::FrameStamp* previousShown = nullptr;
    uint64_t previousShownFrame = 0;
    for (size_t i = 0; i < count; ++i) {
        const FrameCadenceSample& sample = cadence.samples.GetAt(i);
        if (newestUs - sample.handoffUs > WINDOW_US) { continue; }
        ++summary.frames;
        const Render::FrameStamp* done = snapshot.GpuDone(sample.renderFrame);
        const Render::FrameStamp* shown = snapshot.Shown(sample.renderFrame);
        if (done) { tickToGpuDone.PushBack(static_cast<float>(done->us - sample.tickStartUs) / 1000.0f); }
        if (shown) {
            tickToShown.PushBack(static_cast<float>(shown->us - sample.tickStartUs) / 1000.0f);
            ++summary.shown;
            if (previousShown && summary.grid.periodUs > 0.0) {
                const int64_t refreshes = std::llround(static_cast<double>(shown->us - previousShown->us) / summary.grid.periodUs);
                if (refreshes > static_cast<int64_t>((sample.renderFrame - previousShownFrame) * summary.interval)) { ++summary.late; }
            }
            previousShown = shown;
            previousShownFrame = sample.renderFrame;
        }
        else if (done && done->us >= summary.grid.generationStartUs && summary.grid.source == Render::VsyncGridSource::Vblank) {
            ++summary.dropped;
        }
        const FrameStageTimes times = snapshot.Times(sample.renderFrame, sample.tickStartUs, sample.handoffUs);
        for (uint32_t stage = 0; stage < FRAME_STAGE_COUNT; ++stage) {
            if (times.ms[stage] >= 0.0f) { stages[stage].PushBack(times.ms[stage]); }
        }
    }
    summary.tickToGpuDoneP50P95P99 = {Percentile(tickToGpuDone, 0.5), Percentile(tickToGpuDone, 0.95), Percentile(tickToGpuDone, 0.99)};
    summary.tickToShownP50P95P99 = {Percentile(tickToShown, 0.5), Percentile(tickToShown, 0.95), Percentile(tickToShown, 0.99)};
    for (uint32_t stage = 0; stage < FRAME_STAGE_COUNT; ++stage) {
        summary.stageP50[stage] = Percentile(stages[stage], 0.5);
        summary.stageP95[stage] = Percentile(stages[stage], 0.95);
    }
    return summary;
}

float FramePacing::TakeGameWaitMs()
{
    const float waitMs = gameWaitMs;
    gameWaitMs = 0.0f;
    return waitMs;
}

bool FramePacing::TakePendingTick(TickStart& tick)
{
    if (pendingCatchUpTicks > 0) {
        --pendingCatchUpTicks;
        tick.bCatchUpTick = true;
        return true;
    }
    if (bPendingRenderTick) {
        bPendingRenderTick = false;
        tick.bHaveRenderSlot = true;
        return true;
    }
    return false;
}

uint32_t FramePacing::WaitForVsyncTick(const Render::VsyncGrid& vsyncGrid, const TickInputs& inputs, TickStart& tick)
{
    ZoneScopedN("FramePacing");
    const auto waitStart = std::chrono::steady_clock::now();
    const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(waitStart.time_since_epoch()).count();
    {
        FrameMiss miss{};
        const uint32_t misses = planner.Update(vsyncGrid, context->frameStageStamps, SLACK_MARGIN_US, miss);
        if (misses > 0) {
            missesSinceLog += misses;
            if (miss.lateUs >= worstMiss.lateUs) { worstMiss = miss; }
        }
    }
    if (missesSinceLog > 0 && nowUs - missLogUs >= 1'000'000) {
        LOG_TRACE(Engine, "Frame pacing: {} frame(s) missed their vsync, worst frame {} by {:.2f} ms; skipped vsyncs to drain the queue, lead now {:.2f} ms", missesSinceLog,
                 worstMiss.renderFrame, static_cast<double>(worstMiss.lateUs) / 1000.0, static_cast<double>(planner.LeadUs()) / 1000.0);
        missesSinceLog = 0;
        worstMiss = {};
        missLogUs = nowUs;
    }

    const int64_t leadUs = planner.LeadInUseUs(inputs.fixedLeadMs);

    CapFramesInFlight(vsyncGrid.periodUs * planner.Interval());
    const FramePlan plan = planner.Plan(vsyncGrid, SteadyNowUs(), leadUs);
    Platform::PreciseSleepUntil(std::chrono::steady_clock::time_point{std::chrono::microseconds(plan.wakeUs)});
    tick.bHaveRenderSlot = frameSync->gameFrames.AcquireFor(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>(Physics::PHYSICS_TIMESTEP)));
    gameWaitMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count();
    return plan.slots;
}

void FramePacing::WaitForUnpacedTick(const TickInputs& inputs, TickStart& tick)
{
    ZoneScopedN("FramePacing");
    const auto waitStart = std::chrono::steady_clock::now();
    CapFramesInFlight(inputs.frameLimit > 0 ? 1e6 / static_cast<double>(inputs.frameLimit) : 0.0);
    if (inputs.frameLimit > 0) {
        const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / static_cast<double>(inputs.frameLimit)));
        nextFrameTime += interval;
        const auto now = std::chrono::steady_clock::now();
        if (now < nextFrameTime) {
            Platform::PreciseSleepUntil(nextFrameTime);
        }
        else {
            nextFrameTime = now;
        }
    }
    else {
        nextFrameTime = std::chrono::steady_clock::now();
    }

    // Tick when render can take a snapshot or the next fixed physics step is due; the timestep-length fallback keeps housekeeping alive while render stalls.
    if (inputs.untilPhysicsStepS > 0.0f) {
        tick.bHaveRenderSlot = frameSync->gameFrames.AcquireFor(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>(inputs.untilPhysicsStepS)));
    }
    gameWaitMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count();
}

void FramePacing::QueuePendingTicks(uint32_t ticks, TickStart& tick)
{
    // The render slot is kept for the last tick; without one every tick is a catch-up
    constexpr uint32_t MAX_CATCH_UP_TICKS = 3;
    const uint32_t catchUps = std::min(tick.bHaveRenderSlot ? ticks - 1 : ticks, MAX_CATCH_UP_TICKS);
    pendingCatchUpTicks = catchUps - 1;
    bPendingRenderTick = tick.bHaveRenderSlot;
    tick.bHaveRenderSlot = false;
    tick.bCatchUpTick = true;
}

TickStart FramePacing::FinishTick(TickStart tick, const Render::VsyncGrid& vsyncGrid, uint32_t slots)
{
    tick.tickStartUs = SteadyNowUs();
    if (!tick.bVsyncTicks) {
        planner.Invalidate();
        return tick;
    }
    tick.tickDelta = static_cast<float>(vsyncGrid.periodUs * 1e-6) * static_cast<float>(slots);
    return tick;
}

void FramePacing::CapFramesInFlight(double targetSpacingUs)
{
    const uint64_t maxInFlight = framesInFlight.Update(cadence, context->frameStageStamps, targetSpacingUs);
    const uint64_t nextFrame = context->currentRenderFrame;
    if (nextFrame < maxInFlight) { return; }
    ZoneScopedN("FramesInFlightCap");
    constexpr uint64_t CAP_TIMEOUT_NS = 100'000'000;
    renderThread->WaitGpuDone(nextFrame - maxInFlight, CAP_TIMEOUT_NS);
}
} // Engine
