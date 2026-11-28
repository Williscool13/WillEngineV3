//
// Created by William on 2026-11-28.
//

#include "vblank_waiter.h"

#include <Windows.h>
#include <winternl.h>
#include <d3dkmthk.h>

namespace Platform
{
VblankWaiter::~VblankWaiter()
{
    Close();
}

bool VblankWaiter::Open(void* nativeWindow)
{
    Close();
    if (!nativeWindow) { return false; }
    const HMONITOR monitor = MonitorFromWindow(static_cast<HWND>(nativeWindow), MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) { return false; }

    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME openInfo{};
    static_assert(sizeof(openInfo.DeviceName) == sizeof(info.szDevice));
    memcpy(openInfo.DeviceName, info.szDevice, sizeof(info.szDevice));
    if (D3DKMTOpenAdapterFromGdiDisplayName(&openInfo) != 0) { return false; }

    adapter = openInfo.hAdapter;
    vidPnSourceId = openInfo.VidPnSourceId;
    bOpen = true;
    const int written = WideCharToMultiByte(CP_UTF8, 0, info.szDevice, -1, monitorName.buf, sizeof(monitorName.buf), nullptr, nullptr);
    monitorName.len = written > 0 ? static_cast<size_t>(written - 1) : 0;
    monitorName.buf[monitorName.len] = '\0';
    return true;
}

void VblankWaiter::Close()
{
    if (!bOpen) { return; }
    D3DKMT_CLOSEADAPTER closeInfo{.hAdapter = adapter};
    D3DKMTCloseAdapter(&closeInfo);
    bOpen = false;
    adapter = 0;
    vidPnSourceId = 0;
    monitorName.Clear();
}

int32_t VblankWaiter::Wait() const
{
    if (!bOpen) { return static_cast<int32_t>(STATUS_INVALID_HANDLE); }
    const D3DKMT_WAITFORVERTICALBLANKEVENT waitInfo{.hAdapter = adapter, .hDevice = 0, .VidPnSourceId = vidPnSourceId};
    return static_cast<int32_t>(D3DKMTWaitForVerticalBlankEvent(&waitInfo));
}

void SetCurrentThreadTimeCritical()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
}
} // Platform
