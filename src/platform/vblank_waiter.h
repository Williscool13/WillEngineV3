//
// Created by William on 2026-11-28.
//

#ifndef WILL_ENGINE_VBLANK_WAITER_H
#define WILL_ENGINE_VBLANK_WAITER_H

#include <cstdint>

#include "core/containers/inline_string.h"

namespace Platform
{
/** Blocks on the vblanks of the monitor a window is on, whatever way its frames are presented. */
class VblankWaiter
{
public:
    VblankWaiter() = default;

    VblankWaiter(const VblankWaiter&) = delete;

    VblankWaiter& operator=(const VblankWaiter&) = delete;

    ~VblankWaiter();

    /**
     * @param nativeWindow HWND; the monitor holding most of it is used
     * @returns false when that monitor's vblank cannot be waited on
     */
    bool Open(void* nativeWindow);

    void Close();

    /**
     * Blocks the calling thread until the monitor's next vblank.
     * @returns 0, or the NTSTATUS of a failed wait, such as the monitor going away
     */
    int32_t Wait() const;

    /** GDI name of the open monitor, such as \\.\DISPLAY2. */
    [[nodiscard]] const char* MonitorName() const { return monitorName.c_str(); }

private:
    uint32_t adapter{0};
    uint32_t vidPnSourceId{0};
    bool bOpen{false};
    Core::InlineString<32> monitorName{};
};

/** Raises the calling thread to time critical, for threads that only wake to stamp an event. */
void SetCurrentThreadTimeCritical();
} // Platform

#endif //WILL_ENGINE_VBLANK_WAITER_H
