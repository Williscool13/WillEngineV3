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
    /**
     * Collects the gaps between shown times, then picks the starting period from them.
     * @param shownUs when the next present in order was shown
     * @param hintPeriodUs display refresh period, 0 if unknown
     * @returns true once the period is set
     */
    bool Bootstrap(int64_t shownUs, double hintPeriodUs);

    /**
     * @param hintPeriodUs display refresh period, 0 if unknown
     * @returns the hint when the collected gaps agree with it, otherwise the period measured from them; 0 if neither is usable
     */
    [[nodiscard]] double ChooseSeedPeriod(double hintPeriodUs) const;

    /** Anchors on the first shown time, then nudges phase and period toward each one near the grid. */
    void Track(int64_t shownUs);

    [[nodiscard]] VsyncGrid Current() const;

    Core::Array<int64_t, BOOTSTRAP_GAPS> bootstrapGaps{};
    uint32_t bootstrapCount{0};
    int64_t lastUs{0};
    bool bHasLast{false};

    double periodUs{0.0};
    double seedPeriodUs{0.0};
    double seedHintUs{0.0};
    bool bSeededFromHint{false};
    bool bLockLogged{false};
    int64_t anchorIndex{0};
    double anchorUs{0.0};
    bool bHasAnchor{false};
    uint32_t lockedStamps{0};
    double errorUs{0.0};
    uint32_t rejectRun{0};
    uint32_t generation{0};
};
} // Render

#endif //WILL_ENGINE_VSYNC_GRID_H
