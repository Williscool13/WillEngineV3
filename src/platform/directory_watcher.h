//
// Created by William on 2026-01-23.
//

#ifndef WILL_ENGINE_DIRECTORY_WATCHER_H
#define WILL_ENGINE_DIRECTORY_WATCHER_H

#include <chrono>
#include <cstdint>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#include "core/containers/inline_function.h"

namespace Platform
{
enum WatchEvent : uint32_t
{
    WATCH_WRITES = 1u << 0,
    WATCH_NAMES = 1u << 1,
};

class DirectoryWatcher
{
public:
    using Callback = Core::InlineFunction<void()>;

    DirectoryWatcher() = default;

    ~DirectoryWatcher();

    DirectoryWatcher(const DirectoryWatcher&) = delete;

    DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;

    /**
     * @param directory Directory to watch (must be a directory, not a file path).
     * @param cb Callback fired after debounce when a matching change is detected.
     * @param debounceSeconds Seconds to wait after the last change before firing.
     * @param filterFilename If non-null, only changes to this filename (e.g. "game.dll") trigger the callback; a leading '*' matches by suffix.
     * @param events WatchEvent bits
     */
    bool Start(const char* directory, Callback cb, float debounceSeconds = 0.2f, const char* filterFilename = nullptr, uint32_t events = WATCH_WRITES);

    void Stop();

    void Poll();

    float GetTimeSinceLastTrigger() const;

private:
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    OVERLAPPED overlapped{};
    char buffer[4096];
    DWORD notifyFilter = 0;
#endif
    Callback callback;
    std::wstring filterFilenameW{};
    std::chrono::steady_clock::time_point lastTrigger{};
    float debounceTime = 1.0f;
    bool pending = false;
};
} // Platform

#endif //WILL_ENGINE_DIRECTORY_WATCHER_H
