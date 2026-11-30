//
// Created by William on 2026-11-26.
//

#ifndef WILL_ENGINE_VSYNC_FRAME_PLANNER_H
#define WILL_ENGINE_VSYNC_FRAME_PLANNER_H

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/containers/array.h"
#include "core/containers/ring_buffer.h"
#include "render/frame_stamp_ring.h"
#include "render/vsync_grid.h"

namespace Engine
{
struct FramePlan
{
    int64_t targetSlot{0};
    int64_t wakeUs{0};
    /** Vsync slots since the previous plan, 1 after a resync. */
    uint32_t slots{1};
};

struct FrameMiss
{
    uint64_t renderFrame{0};
    int64_t lateUs{0};
};

/**
 * Starts each tick a lead ahead of the first vsync its frame can make. The lead estimates tick start to GPU done from recent frames: misses and spare times adjust it automatically.
 * Ticks land every interval vsyncs, the fewest the slowest pipeline stage fits in, so a frame that cannot keep up with the refresh still shows at an even rate.
 */
class VsyncFramePlanner
{
public:
    /**
     * Picks the target vsync and when to wake for it.
     * @param grid latest fit, must be valid
     * @param nowUs steady_clock us
     * @param leadUs budget from tick start to GPU done
     */
    FramePlan Plan(const Render::VsyncGrid& grid, int64_t nowUs, int64_t leadUs);

    /**
     * Records the last plan's target against the frame being handed off.
     * @param renderFrame the handed off frame
     * @param tickStartUs start of the tick that handed it off
     * @param handoffUs when it was handed off
     */
    void OnHandoff(uint64_t renderFrame, int64_t tickStartUs, int64_t handoffUs);

    /**
     * Feeds newly finished frames to the lead. A frame k vsyncs late has k frames queued ahead of it, so the next plan skips k vsyncs.
     * @param grid latest fit
     * @param stamps stage stamps; needs GPU done, uses render pickup and GPU rendered for queue waits
     * @param slackMarginUs how early the worst recent frame should finish before its vsync
     * @param worst the latest miss found
     * @returns misses found since the last call
     */
    uint32_t Update(const Render::VsyncGrid& grid, const Render::FrameStageStamps& stamps, double slackMarginUs, FrameMiss& worst);

    [[nodiscard]] int64_t LeadUs() const { return static_cast<int64_t>(lead.leadUs); }

    [[nodiscard]] uint32_t Interval() const { return intervalOverride > 0 ? intervalOverride : std::max(tickInterval.interval, tickInterval.minInterval); }

    /**
     *
     * @param interval vsyncs per tick, 1 for no floor
     */
    void SetMinInterval(uint32_t interval) { tickInterval.minInterval = interval; }

    /**
     *
     * @param interval vsyncs per tick, 0 for adaptive
     */
    void SetIntervalOverride(uint32_t interval) { intervalOverride = interval; }

    /**
     * @param fixedLeadMs the w.pacing.lead_ms override, 0 when adaptive
     * @returns the lead a tick plans with
     */
    [[nodiscard]] int64_t LeadInUseUs(float fixedLeadMs) const { return fixedLeadMs > 0.0f ? std::llround(static_cast<double>(fixedLeadMs) * 1000.0) : LeadUs(); }

    void Invalidate() { bHasLast = false; }

private:
    struct Target
    {
        uint64_t renderFrame{0};
        int64_t slot{0};
        int64_t tickStartUs{0};
        int64_t handoffUs{0};
        uint32_t generation{0};
        bool bSet{false};
    };

    /**
     * Data point to inform what we determine to be missed frames and time spent in queues.
     */
    struct Sample
    {
        uint64_t renderFrame{0};
        double periodUs{0.0};
        uint32_t interval{1};

        // In the order they happen, steady_clock us; 0 when the stamp was not found
        int64_t tickStartUs{0};
        int64_t handoffUs{0};
        int64_t renderPickupUs{0};
        int64_t gpuRenderedUs{0};
        int64_t gpuDoneUs{0};
        int64_t targetVsyncUs{0};

        /** Negative when late. */
        [[nodiscard]] int64_t SlackUs() const { return targetVsyncUs - gpuDoneUs; }

        [[nodiscard]] int64_t TickToGpuDoneUs() const { return gpuDoneUs - tickStartUs; }

        /** Render thread still busy with an earlier frame, plus the present copy waiting for a swapchain image. */
        [[nodiscard]] int64_t QueueWaitUs() const
        {
            const int64_t renderBusyUs = renderPickupUs != 0 ? std::max<int64_t>(0, renderPickupUs - handoffUs) : 0;
            const int64_t swapchainUs = gpuRenderedUs != 0 ? std::max<int64_t>(0, gpuDoneUs - gpuRenderedUs) : 0;
            return renderBusyUs + swapchainUs;
        }
    };

    static constexpr uint32_t TARGET_HISTORY = 16;
    static constexpr uint32_t TICK_TO_GPU_DONE_HISTORY = 256;
    static constexpr uint32_t SLACK_HISTORY = 128;

    /** Raises the lead on a miss, and lowers it while the worst recent slack has room to spare or frames queue. */
    struct LeadController
    {
        Core::RingBuffer<int64_t, SLACK_HISTORY> slacks{};
        double leadUs{16000.0};
        int64_t lastRaiseUs{0};
        uint64_t lastRealMissFrame{0};

        /**
         * @param sample
         * @param slackMarginUs
         * @param nowUs
         * @returns true when the frame's own work missed its vsync, not queueing
         */
        bool Add(const Sample& sample, double slackMarginUs, int64_t nowUs);
    };

    static constexpr uint32_t MISS_WINDOW = 256;

    /**
     * Continuously adjust intervals based on missed frames. Attempts to reduce intervals that fail doubles the wait time before retrying.
     */
    struct IntervalController
    {
        Core::RingBuffer<int64_t, SLACK_HISTORY> slowestStage{};
        Core::RingBuffer<bool, MISS_WINDOW> missRuns{};
        uint32_t interval{1};
        uint32_t minInterval{1};
        uint32_t appliedMinInterval{1};
        int64_t changedUs{0};
        int64_t triedLowerUs{0};
        int64_t lowerAfterUs{0};
        int64_t triedLowerP50Us{0};
        int64_t failedLowerP50Us{0};
        double lastPeriodUs{0.0};
        bool bLastMissed{false};

        /**
         * @param slowestStageUs the longest of a frame's game, render CPU and GPU stages
         * @param bRealMiss
         * @param bLeadAtCap
         * @param periodUs
         * @param nowUs
         */
        void Add(int64_t slowestStageUs, bool bRealMiss, bool bLeadAtCap, double periodUs, int64_t nowUs);

        void Change(uint32_t newInterval, int64_t nowUs);
    };

    /** Logs the lead once it has held still for a while. */
    struct SettleLog
    {
        Core::RingBuffer<int64_t, TICK_TO_GPU_DONE_HISTORY> tickToGpuDone{};
        double leadUs{0.0};
        int64_t sinceUs{0};
        bool bLogged{false};

        void Add(int64_t tickToGpuDoneUs, const LeadController& lead, int64_t nowUs);
    };

    Core::Array<Target, TARGET_HISTORY> targets{};
    uint64_t nextCheckFrame{0};
    LeadController lead{};
    IntervalController tickInterval{};
    uint32_t intervalOverride{0};
    SettleLog settle{};

    int64_t lastTargetSlot{0};
    uint32_t generation{0};
    bool bHasLast{false};
    uint32_t skipSlots{0};
    int64_t lastSkipWakeUs{0};
};
} // Engine

#endif //WILL_ENGINE_VSYNC_FRAME_PLANNER_H
