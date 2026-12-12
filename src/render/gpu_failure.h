//
// Created by William on 2026-12-11.
//

#ifndef WILL_ENGINE_GPU_FAILURE_H
#define WILL_ENGINE_GPU_FAILURE_H

#include <cstdint>

namespace Render
{
/** Raises the failure for the engine thread, which writes recovery scenes and aborts; parks the caller and aborts itself if that has not happened within a few seconds. */
[[noreturn]] void FailGpu(const char* reason);

[[noreturn]] void FailOnDeviceLost();

/** The reason FailGpu was first raised with, or null. */
const char* GpuFailure();

#ifdef WDEBUG
enum class DebugGpuFault : uint8_t
{
    None,
    Acquire,
    Present,
    PresentWait,
    Stall,
    DeviceLost,
};

void RequestDebugGpuFault(DebugGpuFault fault);

/** True once after RequestDebugGpuFault(fault). */
bool TakeDebugGpuFault(DebugGpuFault fault);
#endif
} // Render

#endif //WILL_ENGINE_GPU_FAILURE_H
