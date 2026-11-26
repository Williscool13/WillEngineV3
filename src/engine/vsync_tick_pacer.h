//
// Created by William on 2026-11-26.
//

#ifndef WILL_ENGINE_VSYNC_TICK_PACER_H
#define WILL_ENGINE_VSYNC_TICK_PACER_H

#include <cstdint>

#include "render/vsync_grid.h"

namespace Engine
{
/** Assigns game ticks to vsync slots, centred on where paced ticks usually land so jitter never flips a slot. */
class VsyncTickPacer
{
public:
    /**
     * @param grid latest fit, must be valid
     * @param tickStartUs when this tick began
     * @param bPaced the tick was released by a render slot; only these move the centre
     * @returns whole vsync slots since the previous call, 1 after a resync
     */
    uint32_t SlotsSince(const Render::VsyncGrid& grid, int64_t tickStartUs, bool bPaced);

    void Invalidate() { bHasLast = false; }

private:
    double centre{0.0};
    int64_t lastSlot{0};
    uint32_t generation{0};
    bool bHasLast{false};
};
} // Engine

#endif //WILL_ENGINE_VSYNC_TICK_PACER_H
