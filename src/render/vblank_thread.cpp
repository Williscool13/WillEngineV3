//
// Created by William on 2026-11-28.
//

#include "vblank_thread.h"

#include <cassert>
#include <chrono>
#include <cstring>

#include <tracy/Tracy.hpp>

#include "render/vsync_grid.h"
#include "utils/logging/log.h"

namespace Render
{
bool VblankThread::Start(void* nativeWindow, VsyncGridFeed* _feed)
{
    assert(!thread.joinable());
    feed = _feed;
    window = nativeWindow;
    if (!waiter.Open(nativeWindow)) {
        if (!bFallbackLogged) {
            LOG_INFO(Renderer, "Vsync grid source: present complete, the window's monitor vblank cannot be waited on");
            bFallbackLogged = true;
        }
        fedMonitor.Clear();
        return false;
    }
    bFallbackLogged = false;

    if (strcmp(fedMonitor.c_str(), waiter.MonitorName()) != 0) {
        LOG_INFO(Renderer, "Vsync grid source: {} vblank", waiter.MonitorName());
        feed->Reset("new vblank monitor");
        feed->SetSource(VsyncGridSource::Vblank);
        fedMonitor = Core::InlineString<32>(waiter.MonitorName());
    }
    bStop.store(false, std::memory_order_relaxed);
    thread = std::jthread([this] { ThreadMain(); });
    return true;
}

void VblankThread::Stop()
{
    if (thread.joinable()) {
        bStop.store(true, std::memory_order_release);
        thread.join();
    }
    waiter.Close();
}

void VblankThread::ThreadMain()
{
    tracy::SetThreadName("VblankThread");
    Platform::SetCurrentThreadTimeCritical();
    constexpr uint32_t FAST_RETRIES = 10;
    constexpr auto FAST_RETRY_DELAY = std::chrono::milliseconds(2);
    constexpr auto SLOW_RETRY_DELAY = std::chrono::milliseconds(100);
    int64_t lastUs = 0;
    uint32_t failedWaits = 0;
    while (!bStop.load(std::memory_order_acquire)) {
        if (const int32_t status = waiter.Wait(); status != 0) {
            if (failedWaits == 0) {
                LOG_WARN(Renderer, "Vblank wait on {} failed with 0x{:08X}, retrying", fedMonitor.c_str(), static_cast<uint32_t>(status));
            }
            if (++failedWaits == FAST_RETRIES) { feed->MarkSourceDown("vblank waits keep failing"); }
            std::this_thread::sleep_for(failedWaits < FAST_RETRIES ? FAST_RETRY_DELAY : SLOW_RETRY_DELAY);
            if (waiter.Open(window) && strcmp(fedMonitor.c_str(), waiter.MonitorName()) != 0) {
                LOG_INFO(Renderer, "Vsync grid source: {} vblank", waiter.MonitorName());
                feed->Reset("new vblank monitor");
                fedMonitor = Core::InlineString<32>(waiter.MonitorName());
                failedWaits = 0;
            }
            lastUs = 0;
            continue;
        }
        if (failedWaits > 0) {
            LOG_INFO(Renderer, "Vblank waits on {} recovered after {} failures", fedMonitor.c_str(), failedWaits);
            failedWaits = 0;
        }
        const int64_t vblankUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        feed->Add(vblankUs);
        if (lastUs != 0) { TracyPlot("Vblank interval ms", static_cast<double>(vblankUs - lastUs) / 1000.0); }
        lastUs = vblankUs;
    }
}
} // Render
