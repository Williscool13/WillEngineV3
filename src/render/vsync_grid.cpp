//
// Created by William on 2026-11-26.
//

#include "vsync_grid.h"

#include <algorithm>
#include <cmath>

#include "utils/logging/log.h"

namespace Render
{
void VsyncGridPublisher::Publish(const VsyncGrid& grid)
{
    const uint32_t s = sequence.load(std::memory_order_relaxed);
    sequence.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    anchorIndex.store(grid.anchorIndex, std::memory_order_relaxed);
    anchorUs.store(grid.anchorUs, std::memory_order_relaxed);
    periodUs.store(grid.periodUs, std::memory_order_relaxed);
    generation.store(grid.generation, std::memory_order_relaxed);
    bValid.store(grid.bValid, std::memory_order_relaxed);
    source.store(grid.source, std::memory_order_relaxed);
    bSourceDown.store(grid.bSourceDown, std::memory_order_relaxed);
    sinceUs.store(grid.generationStartUs, std::memory_order_relaxed);
    bDropsStaleFrames.store(grid.bDropsStaleFrames, std::memory_order_relaxed);
    sequence.store(s + 2, std::memory_order_release);
}

VsyncGrid VsyncGridPublisher::Read() const
{
    while (true) {
        const uint32_t before = sequence.load(std::memory_order_acquire);
        if (before & 1u) { continue; }
        VsyncGrid grid{};
        grid.anchorIndex = anchorIndex.load(std::memory_order_relaxed);
        grid.anchorUs = anchorUs.load(std::memory_order_relaxed);
        grid.periodUs = periodUs.load(std::memory_order_relaxed);
        grid.generation = generation.load(std::memory_order_relaxed);
        grid.bValid = bValid.load(std::memory_order_relaxed);
        grid.source = source.load(std::memory_order_relaxed);
        grid.bSourceDown = bSourceDown.load(std::memory_order_relaxed);
        grid.generationStartUs = sinceUs.load(std::memory_order_relaxed);
        grid.bDropsStaleFrames = bDropsStaleFrames.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence.load(std::memory_order_relaxed) == before) { return grid; }
    }
}

static constexpr double MIN_PERIOD_US = 1000.0;
static constexpr double MAX_PERIOD_US = 50000.0;
static constexpr double PHASE_GAIN = 0.05;
static constexpr double PERIOD_GAIN = 0.002;
static constexpr double ERROR_RATE = 0.05;
static constexpr double REJECT_OFFSET = 0.25;
static constexpr uint32_t REJECT_RESET = 30;
static constexpr double SEED_TOLERANCE = 0.01;
static constexpr double HINT_GRID_TOLERANCE = 0.2;
static constexpr uint32_t HINT_GRID_MIN_GAPS = VsyncGridFitter::BOOTSTRAP_GAPS * 3 / 4;
static constexpr uint32_t LOCK_STAMPS = 64;
static constexpr double MAX_ERROR_US = 1000.0;

using BootstrapGaps = Core::Array<int64_t, VsyncGridFitter::BOOTSTRAP_GAPS>;

static bool IsPeriod(double us)
{
    return us >= MIN_PERIOD_US && us <= MAX_PERIOD_US;
}

/** Total time over total vsync steps, steps counted in units of unitUs; averages wake jitter over the whole span. */
static double PeriodOverSpan(const BootstrapGaps& gaps, double unitUs)
{
    int64_t spanUs = 0;
    int64_t steps = 0;
    for (const int64_t gap : gaps) {
        spanUs += gap;
        steps += std::max<int64_t>(0, std::llround(static_cast<double>(gap) / unitUs));
    }
    return steps > 0 ? static_cast<double>(spanUs) / static_cast<double>(steps) : 0.0;
}

/** Gaps within HINT_GRID_TOLERANCE of a whole, non-zero multiple of periodUs. */
static uint32_t GapsOnGrid(const BootstrapGaps& gaps, double periodUs)
{
    uint32_t count = 0;
    for (const int64_t gap : gaps) {
        const double ratio = static_cast<double>(gap) / periodUs;
        count += ratio > 0.5 && std::abs(ratio - std::round(ratio)) < HINT_GRID_TOLERANCE ? 1u : 0u;
    }
    return count;
}

void VsyncGridFitter::Reset(const char* reason)
{
    LOG_INFO(Renderer, "Vsync grid reset: {} (generation {})", reason, generation + 1);
    phase = FitPhase::Bootstrap;
    bootstrap = {};
    tracker = {};
    seedHintUs = 0.0;
    bSeededFromHint = false;
    bLockLogged = false;
    ++generation;
}

VsyncGrid VsyncGridFitter::Add(int64_t shownUs, double hintPeriodUs)
{
    const bool bHintChanged = IsPeriod(hintPeriodUs) && seedHintUs > 0.0 && std::abs(hintPeriodUs - seedHintUs) > seedHintUs * SEED_TOLERANCE;
    if (bHintChanged) { Reset("display refresh changed"); }

    if (phase == FitPhase::Bootstrap) {
        if (!bootstrap.Add(shownUs)) { return Current(); }
        const double seed = bootstrap.ChooseSeed(hintPeriodUs);
        if (!IsPeriod(seed)) { return Current(); }
        tracker.Begin(seed, shownUs);
        seedHintUs = IsPeriod(hintPeriodUs) ? hintPeriodUs : 0.0;
        bSeededFromHint = seed == hintPeriodUs;
        phase = FitPhase::Tracking;
        return Current();
    }

    switch (tracker.Fit(shownUs)) {
        case FitResult::Accepted:
            if (!bLockLogged && tracker.IsLocked()) {
                bLockLogged = true;
                LOG_INFO(Renderer, "Vsync grid locked: period {:.4f} ms, seeded from {} (generation {})", tracker.periodUs / 1000.0, bSeededFromHint ? "display refresh" : "measured gaps", generation);
            }
            break;
        case FitResult::Rejected:
            break;
        case FitResult::TooManyRejects:
            Reset("too many shown times off the grid");
            break;
        case FitResult::Drifted:
            Reset("period drifted from its seed");
            break;
    }
    return Current();
}

VsyncGrid VsyncGridFitter::Current() const
{
    VsyncGrid grid{.generation = generation};
    if (phase != FitPhase::Tracking) { return grid; }
    grid.anchorIndex = tracker.anchorIndex;
    grid.anchorUs = static_cast<int64_t>(tracker.anchorUs);
    grid.periodUs = tracker.periodUs;
    grid.bValid = tracker.IsLocked();
    grid.generationStartUs = tracker.beginUs;
    return grid;
}

bool VsyncGridFitter::GridBootstrap::Add(int64_t shownUs)
{
    if (bHasLast) { gaps[count++] = shownUs - lastUs; }
    bHasLast = true;
    lastUs = shownUs;
    if (count < BOOTSTRAP_GAPS) { return false; }
    count = 0;
    return true;
}

double VsyncGridFitter::GridBootstrap::ChooseSeed(double hintPeriodUs) const
{
    // Hz change redundancy
    const bool bHintMatches = IsPeriod(hintPeriodUs)
                              && GapsOnGrid(gaps, hintPeriodUs) >= HINT_GRID_MIN_GAPS
                              && std::abs(PeriodOverSpan(gaps, hintPeriodUs) - hintPeriodUs) <= hintPeriodUs * SEED_TOLERANCE;
    if (bHintMatches) { return hintPeriodUs; }

    BootstrapGaps sorted = gaps;
    std::sort(sorted.begin(), sorted.end());
    const double median = static_cast<double>(sorted[BOOTSTRAP_GAPS / 2]);
    return IsPeriod(median) ? PeriodOverSpan(gaps, median) : 0.0;
}

void VsyncGridFitter::GridTracker::Begin(double seedUs, int64_t shownUs)
{
    *this = {};
    beginUs = shownUs;
    anchorUs = static_cast<double>(shownUs);
    periodUs = seedUs;
    seedPeriodUs = seedUs;
}

VsyncGridFitter::FitResult VsyncGridFitter::GridTracker::Fit(int64_t shownUs)
{
    const int64_t index = anchorIndex + std::llround((static_cast<double>(shownUs) - anchorUs) / periodUs);
    const double predictedUs = anchorUs + static_cast<double>(index - anchorIndex) * periodUs;
    const double offsetUs = static_cast<double>(shownUs) - predictedUs;
    if (std::abs(offsetUs) > periodUs * REJECT_OFFSET) {
        return ++rejectRun >= REJECT_RESET ? FitResult::TooManyRejects : FitResult::Rejected;
    }
    rejectRun = 0;

    const int64_t steps = std::max<int64_t>(1, index - anchorIndex);
    anchorIndex = index;
    anchorUs = predictedUs + offsetUs * PHASE_GAIN;
    periodUs += offsetUs * PERIOD_GAIN / static_cast<double>(steps);
    errorUs += (std::abs(offsetUs) - errorUs) * ERROR_RATE;
    ++lockedStamps;
    bLocked = bLocked || (lockedStamps >= LOCK_STAMPS && errorUs < MAX_ERROR_US);
    if (std::abs(periodUs - seedPeriodUs) > seedPeriodUs * SEED_TOLERANCE) { return FitResult::Drifted; }
    return FitResult::Accepted;
}

bool VsyncGridFitter::GridTracker::IsLocked() const
{
    return bLocked;
}
} // Render
