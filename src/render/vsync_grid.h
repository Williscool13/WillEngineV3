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
/** Vsync k happens at anchorUs + (k - anchorIndex) * periodUs (steady_clock us); indices restart when generation changes. */
struct VsyncGrid
{
    int64_t anchorIndex{0};
    int64_t anchorUs{0};
    double periodUs{0.0};
    uint32_t generation{0};
    bool bValid{false};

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
    std::atomic<bool> bValid{false};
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
        /** @returns true when BOOTSTRAP_GAPS gaps are collected; collection then starts over */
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
        /** Anchors the grid on shownUs. */
        void Begin(double seedUs, int64_t shownUs);

        FitResult Fit(int64_t shownUs);

        [[nodiscard]] bool IsLocked() const;

        int64_t anchorIndex{0};
        double anchorUs{0.0};
        double periodUs{0.0};
        double seedPeriodUs{0.0};
        double errorUs{0.0};
        uint32_t lockedStamps{0};
        uint32_t rejectRun{0};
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
} // Render

#endif //WILL_ENGINE_VSYNC_GRID_H
