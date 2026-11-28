//
// Created by William on 2026-11-28.
//

#ifndef WILL_ENGINE_VBLANK_THREAD_H
#define WILL_ENGINE_VBLANK_THREAD_H

#include <atomic>
#include <thread>

#include "core/containers/inline_string.h"
#include "platform/vblank_waiter.h"

namespace Render
{
class VsyncGridFeed;

/** A thread that stamps each vblank of the window's monitor and feeds the vsync grid. */
class VblankThread
{
public:
    /**
     * Resets the feed only when the monitor differs from the one it fed last.
     * @param nativeWindow HWND of the presenting window
     * @param feed fed until Stop
     * @returns false when the window's monitor cannot be waited on; the feed is then the caller's
     */
    bool Start(void* nativeWindow, VsyncGridFeed* feed);

    void Stop();

private:
    void ThreadMain();

    Platform::VblankWaiter waiter{};
    void* window{};
    VsyncGridFeed* feed{};
    std::jthread thread;
    std::atomic<bool> bStop{false};
    /** Empty when the feed holds no grid from this thread. */
    Core::InlineString<32> fedMonitor{};
    bool bFallbackLogged{false};
};
} // Render

#endif //WILL_ENGINE_VBLANK_THREAD_H
