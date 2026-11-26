//
// Created by William on 2026-11-26.
//

#include "vsync_tick_pacer.h"

#include <cmath>

namespace Engine
{
uint32_t VsyncTickPacer::SlotsSince(const Render::VsyncGrid& grid, int64_t tickStartUs, bool bPaced)
{
    constexpr double CENTRE_RATE = 0.002;

    const double slot = grid.SlotAt(tickStartUs);
    const double fraction = slot - std::floor(slot);
    const bool bResync = !bHasLast || grid.generation != generation;
    if (bResync) {
        centre = fraction;
        generation = grid.generation;
    }
    else if (bPaced) {
        double offset = fraction - centre;
        offset -= std::round(offset);
        centre += offset * CENTRE_RATE;
    }

    const int64_t index = std::llround(slot - centre);
    const int64_t elapsed = bResync ? 1 : index - lastSlot;
    lastSlot = index;
    bHasLast = true;
    return elapsed > 0 ? static_cast<uint32_t>(elapsed) : 0u;
}
} // Engine
