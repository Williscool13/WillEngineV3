//
// Created by William on 2025-12-24.
//

#include "thread_utils.h"

#include <Windows.h>

namespace Platform
{
void SetThreadName(const char* name) {
    wchar_t wname[256];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 256);
    SetThreadDescription(GetCurrentThread(), wname);
}

void PreciseSleepUntil(std::chrono::steady_clock::time_point deadline)
{
    struct Timer
    {
        HANDLE handle{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};

        ~Timer()
        {
            if (handle) { CloseHandle(handle); }
        }
    };
    thread_local Timer timer;
    constexpr auto SPIN = std::chrono::microseconds(200);

    const auto remaining = deadline - std::chrono::steady_clock::now();
    if (timer.handle && remaining > SPIN) {
        LARGE_INTEGER due{};
        due.QuadPart = -std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>>(remaining - SPIN).count();
        if (SetWaitableTimerEx(timer.handle, &due, 0, nullptr, nullptr, nullptr, 0)) {
            WaitForSingleObject(timer.handle, INFINITE);
        }
    }
    while (std::chrono::steady_clock::now() < deadline) {
        YieldProcessor();
    }
}
} // Platform
