//
// Created by William on 2026-11-28.
//

#ifndef WILL_ENGINE_FRAME_PACING_H
#define WILL_ENGINE_FRAME_PACING_H

#include <chrono>
#include <cstdint>

#include "core/containers/ring_buffer.h"
#include "engine/frame_cadence.h"
#include "engine/frame_pacing_monitor.h"
#include "engine/vsync_frame_planner.h"

namespace Render
{
class RenderThread;
struct FrameSync;
}

namespace Engine
{
struct EngineContext;

struct TickStart
{
    int64_t tickStartUs{0};
    float tickDelta{-1.0f};
    bool bHaveRenderSlot{false};
    bool bCatchUpTick{false};
    bool bVsyncTicks{false};
};

/** Percentiles over the last second of handoffs, ms; -1 where nothing was measured. */
struct PacingSummary
{
    uint32_t frames{0};
    Render::VsyncGrid grid{};
    double leadMs{0.0};
    uint32_t interval{1};
    Core::Array<float, 3> tickToGpuDoneP50P95P99{-1.0f, -1.0f, -1.0f};
    Core::Array<float, 3> tickToShownP50P95P99{-1.0f, -1.0f, -1.0f};
    /** Shown frames that came more refreshes after the previous shown one than the interval allows for the frames handed off between them. */
    uint32_t late{0};
    uint32_t shown{0};
    /** Finished frames a newer one replaced before they were shown. */
    uint32_t dropped{0};
    Core::Array<float, FRAME_STAGE_COUNT> stageP50{};
    Core::Array<float, FRAME_STAGE_COUNT> stageP95{};
};

struct TickInputs
{
    int32_t frameLimit{0};
    /** 0 = adaptive. Any value = override by debug. */
    float fixedLeadMs{0.0f};
    /** 0 = adaptive. Any value = override by debug or VSyncMode::Full. */
    uint32_t fixedInterval{0};
    bool bVsync{true};
    bool bSnapFrameLimit{false};
    bool bVrr{false};
    /** Until the next fixed physics step, the physics timestep when physics is not stepping. */
    float untilPhysicsStepS{0.0f};
};

/**
 * 2 frames in flight overlap the game with either render CPU or GPU, not both.
 * 3 when a frame's game, render CPU, and GPU stages together outlast two tick spacings. As long as game + render CPU > render GPU
 */
class FramesInFlightController
{
public:
    /**
     * Feeds frames the GPU rendered since the last call.
     * @param cadence handoffs, for each frame's game stage
     * @param stamps
     * @param targetSpacingUs time between ticks the pacing aims for, 0 when unlimited
     * @returns frames in flight to allow
     */
    uint64_t Update(const FrameCadence& cadence, const Render::FrameStageStamps& stamps, double targetSpacingUs);

private:
    static constexpr uint32_t HISTORY = 128;

    Core::RingBuffer<int64_t, HISTORY> stageSumUs{};
    Core::RingBuffer<int64_t, HISTORY> gpuUs{};
    uint64_t nextCheckFrame{0};
    uint64_t framesInFlight{2};
};

/** Decides when each game tick starts and with what delta, and records each handoff for the pacing logs and get_frame_cadence. Engine thread only. */
class FramePacing
{
public:
    void Init(const EngineContext* context, Render::RenderThread* renderThread, Render::FrameSync* frameSync);

    /**
     * Waits for this tick's start and picks its delta: under vsync ticks, lead before its target vsync, one interval per tick, skipped intervals run first as catch-up ticks.
     * @param inputs
     */
    TickStart BeginTick(const TickInputs& inputs);

    /**
     *
     * @param grid
     * @param frameLimit
     * @param bSnapFrameLimit
     */
    [[nodiscard]] static bool UsesVsyncTicks(const Render::VsyncGrid& grid, int32_t frameLimit, bool bSnapFrameLimit);

    /**
     * After PrepareFrame of a tick that renders.
     * @param tick the tick that handed the frame off
     * @param contentDtMs game time the frame covers
     * @param frameCount game frames ticked so far
     * @param cameraPos main view camera
     * @param cameraForward main view camera
     */
    void OnHandoff(const TickStart& tick, float contentDtMs, uint64_t frameCount, const glm::vec3& cameraPos, const glm::vec3& cameraForward);

    /**
     * Resets it.
     * @returns time BeginTick spent waiting since the last call
     */
    float TakeGameWaitMs();

    /** The last tick of a split wake, holding its render slot, is still to come. */
    [[nodiscard]] bool IsRenderTickPending() const { return bPendingRenderTick; }

    [[nodiscard]] const FrameCadence& Cadence() const { return cadence; }

    [[nodiscard]] const VsyncFramePlanner& Planner() const { return planner; }

    /**
     * Engine thread.
     * @param fixedLeadMs the w.pacing.lead_ms override, 0 when adaptive
     */
    [[nodiscard]] PacingSummary Summarize(float fixedLeadMs) const;

private:
    /**
     * A catch-up tick first, then the render tick, left by a split wake.
     * @param tick
     * @returns false when none is pending
     */
    bool TakePendingTick(TickStart& tick);

    /**
     * Lead before the next vsync the frame can make, then a render slot.
     * @param vsyncGrid
     * @param inputs
     * @param tick
     * @returns vsyncs advanced since the last plan
     */
    uint32_t WaitForVsyncTick(const Render::VsyncGrid& vsyncGrid, const TickInputs& inputs, TickStart& tick);

    /**
     * Frame limit if any, then a render slot or the next physics step.
     * @param inputs
     * @param tick
     */
    void WaitForUnpacedTick(const TickInputs& inputs, TickStart& tick);

    /**
     * Makes this tick a catch-up and queues the rest, the render slot kept for the last one.
     * @param ticks ticks the wake covers
     * @param tick
     */
    void QueuePendingTicks(uint32_t ticks, TickStart& tick);

    /**
     * Stamps the tick start and its delta: slots vsync periods, or measured when not vsync paced.
     * @param tick
     * @param vsyncGrid
     * @param slots
     */
    TickStart FinishTick(TickStart tick, const Render::VsyncGrid& vsyncGrid, uint32_t slots);

    /**
     * Waits until the GPU has finished all but framesInFlight - 1 handed off frames, so a stall cannot back frames up into the frame buffers and swapchain.
     * @param targetSpacingUs time between ticks the pacing aims for, 0 when unlimited
     */
    void CapFramesInFlight(double targetSpacingUs);

    const EngineContext* context{};
    Render::RenderThread* renderThread{};
    Render::FrameSync* frameSync{};

    FrameCadence cadence{};
    VsyncFramePlanner planner{};
    FramePacingMonitor monitor{};
    FramesInFlightController framesInFlight{};

    std::chrono::steady_clock::time_point nextFrameTime{};
    float gameWaitMs{0.0f};
    uint32_t pendingCatchUpTicks{0};
    bool bPendingRenderTick{false};
    uint32_t pendingTickSlots{1};
    int64_t missLogUs{0};
    uint32_t missesSinceLog{0};
    FrameMiss worstMiss{};
};
} // Engine

#endif //WILL_ENGINE_FRAME_PACING_H
