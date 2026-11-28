//
// Created by William on 2026-11-28.
//

#ifndef WILL_ENGINE_FRAME_PACING_H
#define WILL_ENGINE_FRAME_PACING_H

#include <chrono>
#include <cstdint>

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

struct TickInputs
{
    int32_t frameLimit{0};
    /** 0 = adaptive. Any value = override by debug. */
    float fixedLeadMs{0.0f};
    /** Until the next fixed physics step, the physics timestep when physics is not stepping. */
    float untilPhysicsStepS{0.0f};
};

/** Decides when each game tick starts and with what delta, and records each handoff for the pacing logs and get_frame_cadence. Engine thread only. */
class FramePacing
{
public:
    void Init(const EngineContext* context, Render::RenderThread* renderThread, Render::FrameSync* frameSync);

    /** Waits for this tick's start and picks its delta: under vsync ticks, lead before its target vsync, one vsync per tick, with skipped vsyncs run first as catch-up ticks without PrepareFrame. */
    TickStart BeginTick(const TickInputs& inputs);

    /**
     * After PrepareFrame of a tick that renders.
     * @param tick the tick that handed the frame off
     * @param contentDtMs game time the frame covers
     * @param frameCount game frames ticked so far
     * @param cameraPos main view camera
     * @param cameraForward main view camera
     */
    void OnHandoff(const TickStart& tick, float contentDtMs, uint64_t frameCount, const glm::vec3& cameraPos, const glm::vec3& cameraForward);

    /** @returns time BeginTick spent waiting since the last call, and resets it */
    float TakeGameWaitMs();

    /** The last tick of a split wake, holding its render slot, is still to come. */
    [[nodiscard]] bool IsRenderTickPending() const { return bPendingRenderTick; }

    [[nodiscard]] const FrameCadence& Cadence() const { return cadence; }

    [[nodiscard]] const VsyncFramePlanner& Planner() const { return planner; }

private:
    /** A catch-up tick first, then the render tick, left by a split wake. */
    bool TakePendingTick(TickStart& tick);

    /**
     * Lead before the next vsync the frame can make, then a render slot.
     * @returns vsyncs advanced since the last plan
     */
    uint32_t WaitForVsyncTick(const Render::VsyncGrid& vsyncGrid, float fixedLeadMs, TickStart& tick);

    /** Frame limit if any, then a render slot or the next physics step. */
    void WaitForUnpacedTick(const TickInputs& inputs, TickStart& tick);

    /** Makes this tick a catch-up and queues the rest of the slots, the render slot kept for the last one. */
    void QueuePendingTicks(uint32_t slots, TickStart& tick);

    /** Stamps the tick start and its delta: slots vsync periods, or measured when not vsync paced. */
    TickStart FinishTick(TickStart tick, const Render::VsyncGrid& vsyncGrid, uint32_t slots);

    /** Waits until the GPU has finished all but framesInFlight - 1 handed off frames, so a stall can never back frames up into the frame buffers and swapchain. */
    void CapFramesInFlight(uint64_t framesInFlight) const;

    const EngineContext* context{};
    Render::RenderThread* renderThread{};
    Render::FrameSync* frameSync{};

    FrameCadence cadence{};
    VsyncFramePlanner planner{};
    FramePacingMonitor monitor{};

    std::chrono::steady_clock::time_point nextFrameTime{};
    float gameWaitMs{0.0f};
    uint32_t pendingCatchUpTicks{0};
    bool bPendingRenderTick{false};
    int64_t missLogUs{0};
    uint32_t missesSinceLog{0};
    FrameMiss worstMiss{};
};
} // Engine

#endif //WILL_ENGINE_FRAME_PACING_H
