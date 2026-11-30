//
// Created by William on 2026-11-26.
//

#ifndef WILL_ENGINE_VSYNC_GRID_H
#define WILL_ENGINE_VSYNC_GRID_H

#include <atomic>
#include <cstdint>

#include "core/containers/array.h"

namespace Render
{
enum class VsyncGridSource : uint8_t
{
    /** Present wait completions; on some drivers late, or on another monitor's clock. */
    PresentComplete,
    /** The window's monitor vblank, which we can use to compute a frame's display time. Platform specific. */
    Vblank,
};

/** Vsync k happens at anchorUs + (k - anchorIndex) * periodUs (steady_clock us); indices restart when generation changes. */
struct VsyncGrid
{
    // Where the vsyncs are
    int64_t anchorIndex{0};
    int64_t anchorUs{0};
    double periodUs{0.0};

    // Vsync generation incremented every time we Reset.
    uint32_t generation{0};
    int64_t generationStartUs{0};

    bool bValid{false};
    VsyncGridSource source{VsyncGridSource::PresentComplete};
    /** vblank source keeps failing, such as while the monitor sleeps. */
    bool bSourceDown{false};

    /** FIFO latest ready shows the newest finished image at each vblank and drops older ones. */
    bool bDropsStaleFrames{false};

    [[nodiscard]] double SlotAt(int64_t us) const { return static_cast<double>(anchorIndex) + static_cast<double>(us - anchorUs) / periodUs; }

    [[nodiscard]] int64_t TimeAt(int64_t slot) const { return anchorUs + static_cast<int64_t>(static_cast<double>(slot - anchorIndex) * periodUs); }
};

/** Single writer, any readers (seqlock). */
class VsyncGridPublisher
{
public:
    void Publish(const VsyncGrid& grid);

    [[nodiscard]] VsyncGrid Read() const;

private:
    std::atomic<uint32_t> sequence{0};

    std::atomic<int64_t> anchorIndex{0};
    std::atomic<int64_t> anchorUs{0};
    std::atomic<double> periodUs{0.0};

    std::atomic<uint32_t> generation{0};
    std::atomic<int64_t> sinceUs{0};

    std::atomic<bool> bValid{false};
    std::atomic<VsyncGridSource> source{VsyncGridSource::PresentComplete};
    std::atomic<bool> bSourceDown{false};

    std::atomic<bool> bDropsStaleFrames{false};
};

/**
 * Phase-locks a vsync grid to shown times. Each stamp nudges the phase and, slowly, the period toward its nearest predicted vsync.
 * Stamps far off the grid (late wakes, frames the compositor dropped) are ignored, so no per-present vsync count is needed.
 */
class VsyncGridFitter
{
public:
    static constexpr uint32_t BOOTSTRAP_GAPS = 64;

    /**
     * Starts over under a new generation.
     * @param reason logged with the reset
     */
    void Reset(const char* reason);

    /**
     * @param shownUs when the next present in order was shown
     * @param hintPeriodUs display refresh period, 0 if unknown; seeds the period so a game rendering below refresh is not mistaken for the refresh
     * @returns the current fit; bValid false until it has locked
     */
    VsyncGrid Add(int64_t shownUs, double hintPeriodUs);

private:
    enum class FitPhase : uint8_t { Bootstrap, Tracking };

    enum class FitResult : uint8_t { Accepted, Rejected, TooManyRejects, Drifted };

    /** Collects gaps between shown times to pick the starting period. */
    struct GridBootstrap
    {
        /**
         * @returns true when BOOTSTRAP_GAPS gaps are collected; collection then starts over
         */
        bool Add(int64_t shownUs);

        /**
         * @param hintPeriodUs display refresh period, 0 if unknown
         * @returns the hint when the collected gaps agree with it, otherwise the period measured from them; 0 if neither is usable
         */
        [[nodiscard]] double ChooseSeed(double hintPeriodUs) const;

        Core::Array<int64_t, BOOTSTRAP_GAPS> gaps{};
        uint32_t count{0};
        int64_t lastUs{0};
        bool bHasLast{false};
    };

    /** Nudges phase and period toward each shown time near the grid. */
    struct GridTracker
    {
        /**
         * Anchors the grid on shownUs.
         * @param seedUs starting period
         * @param shownUs
         */
        void Begin(double seedUs, int64_t shownUs);

        FitResult Fit(int64_t shownUs);

        [[nodiscard]] bool IsLocked() const;

        int64_t beginUs{0};
        int64_t anchorIndex{0};
        double anchorUs{0.0};
        double periodUs{0.0};
        double seedPeriodUs{0.0};
        double errorUs{0.0};
        uint32_t lockedStamps{0};
        uint32_t rejectRun{0};
        /** Once locked, only a reset unlocks: noisy stamps around a right period are no reason to stop pacing. */
        bool bLocked{false};
    };

    [[nodiscard]] VsyncGrid Current() const;

    FitPhase phase{FitPhase::Bootstrap};
    GridBootstrap bootstrap{};
    GridTracker tracker{};
    double seedHintUs{0.0};
    bool bSeededFromHint{false};
    bool bLockLogged{false};
    uint32_t generation{0};
};

/** The fitter and the grid it publishes. One source thread at a time adds vblank times. */
class VsyncGridFeed
{
public:
    /**
     * From the source thread, or while none runs.
     * @param reason logged with the reset
     */
    void Reset(const char* reason)
    {
        fitter.Reset(reason);
        grid.Publish(VsyncGrid{});
    }

    /**
     * Resets, and publishes the source as down until the next Add or Reset. From the source thread.
     * @param reason logged with the reset
     */
    void MarkSourceDown(const char* reason)
    {
        fitter.Reset(reason);
        grid.Publish(VsyncGrid{.source = source, .bSourceDown = true});
    }

    /**
     * Only while no source thread runs.
     * @param _source what the next source thread feeds
     */
    void SetSource(VsyncGridSource _source) { source = _source; }

    /**
     * Only while no source thread runs.
     * @param bDrops the swapchain's present mode drops stale frames
     */
    void SetDropsStaleFrames(bool bDrops) { bDropsStaleFrames = bDrops; }

    /**
     * @param vblankUs steady_clock us of a vblank, in order
     */
    void Add(int64_t vblankUs)
    {
        VsyncGrid fit = fitter.Add(vblankUs, refreshHintUs.load(std::memory_order_relaxed));
        fit.source = source;
        fit.bDropsStaleFrames = bDropsStaleFrames;
        grid.Publish(fit);
    }

    /**
     * Any thread, from the window's display mode.
     * @param periodUs
     */
    void SetRefreshHint(double periodUs) { refreshHintUs.store(periodUs, std::memory_order_relaxed); }

    /** The window's display mode refresh period, 0 if unknown. */
    [[nodiscard]] double RefreshHintUs() const { return refreshHintUs.load(std::memory_order_relaxed); }

    /** Invalid until enough vblank times agree, and again after each Reset. */
    [[nodiscard]] const VsyncGridPublisher& Grid() const { return grid; }

private:
    VsyncGridFitter fitter{};
    VsyncGridPublisher grid{};
    std::atomic<double> refreshHintUs{0.0};
    VsyncGridSource source{VsyncGridSource::PresentComplete};
    bool bDropsStaleFrames{false};
};
} // Render

#endif //WILL_ENGINE_VSYNC_GRID_H
