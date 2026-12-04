//
// Created by William on 2026-11-28.
//

#ifndef WILL_ENGINE_WINDOW_HOST_H
#define WILL_ENGINE_WINDOW_HOST_H

#include <atomic>
#include <cstdint>

#include <imgui.h>
#include <SDL3/SDL.h>

#include "core/containers/array.h"
#include "core/containers/vector.h"
#include "core/memory/concurrent_queue_traits.h"

namespace Core
{
class MemoryManager;
}

namespace Render
{
class RenderThread;
}

namespace Engine
{
struct WindowEvent
{
    SDL_Event event;
    char text[64];
};

/**
 * The SDL window and everything done to it. SDL video calls stay on the main thread: other threads post requests that the main thread applies, and read its events
 * through a queue.
 */
class WindowHost
{
public:
    /**
     * Main thread, after SDL_Init.
     * @param memoryManager
     * @param bUnattended open on a secondary monitor without taking focus
     * @param bHeadless keep the window hidden
     * @param outWidth
     * @param outHeight
     */
    void Create(Core::MemoryManager& memoryManager, bool bUnattended, bool bHeadless, int32_t& outWidth, int32_t& outHeight);

    /** Main thread. */
    void Destroy();

    /**
     * Main thread, before the render thread starts.
     * @param renderThread
     */
    void PublishWindowDisplay(Render::RenderThread* renderThread);

    /**
     * Main thread. Queues every SDL event for the engine thread until it posts its exit, and keeps the render thread on the window's display.
     * @param renderThread
     */
    void RunEventLoop(Render::RenderThread* renderThread);

    /**
     * Engine thread.
     * @param out
     * @returns false when no event is queued
     */
    bool PollEvent(WindowEvent& out);

    /** Engine thread, last thing before it exits; ends RunEventLoop. */
    void PostEngineThreadExit() const;

    [[nodiscard]] SDL_Window* Window() const { return window; }

    // Requests, any thread

    /**
     * @param bRelative
     */
    void SetRelativeMouse(bool bRelative);

    /**
     * @param cursor ImGuiMouseCursor, -1 hides the OS cursor
     */
    void SetCursor(int32_t cursor);

    /**
     * @param bActive
     */
    void SetTextInput(bool bActive);

    /**
     * ImGui's text input caret, where the IME candidate box goes.
     * @param x
     * @param y
     * @param lineHeight
     * @param bWantTextInput
     * @param bVisible
     */
    void SetIme(int32_t x, int32_t y, int32_t lineHeight, bool bWantTextInput, bool bVisible);

    /**
     * @param bBorderless borderless fullscreen on the window's display, otherwise windowed
     */
    void SetBorderless(bool bBorderless);

    [[nodiscard]] bool IsBorderless() const { return requests.bBorderless.load(std::memory_order_relaxed); }

    /**
     * Centred on the display, keeping the mode.
     * @param displayIndex in SDL_GetDisplays order
     */
    void MoveToDisplay(int32_t displayIndex);

    /** Logs every display with its mode. */
    void LogDisplays();

    /**
     * Main thread, for ImGui's clipboard callback.
     * @returns the clipboard text, valid until the next call; nullptr when it holds none
     */
    const char* ClipboardTextForImgui();

    void* ClipboardOwner() const { return clipboardOwner; }

private:
    struct Requests
    {
        // Mouse and cursor
        std::atomic<bool> bRelativeMouse{false};
        /** ImGuiMouseCursor, -1 hides the OS cursor. */
        std::atomic<int32_t> cursor{0};

        // Text input and the IME candidate box
        std::atomic<bool> bTextInput{false};
        std::atomic<bool> bImeTextInput{false};
        std::atomic<bool> bImeVisible{false};
        std::atomic<int32_t> imeX{0};
        std::atomic<int32_t> imeY{0};
        std::atomic<int32_t> imeLineHeight{0};

        // Mode and display
        std::atomic<bool> bBorderless{false};
        /** Display to move the window to, in SDL_GetDisplays order; -1 for none. */
        std::atomic<int32_t> displayIndex{-1};
        std::atomic<bool> bLogDisplays{false};
    };

    /** Wakes the main thread to apply the requests; any thread may call it. */
    void RequestUpdate();

    /**
     * Main thread only. SDL_MainThreadCallback with the WindowHost as userdata.
     * @param userdata
     */
    static void ApplyRequests(void* userdata);

    void Apply();

    SDL_Window* window{};
    Core::ConcurrentQueue<WindowEvent>* events{};
    uint32_t engineThreadExitEvent{};
    Requests requests{};

    // Main thread: what the requests last applied
    SDL_DisplayID publishedDisplay{0};
    Core::Array<SDL_Cursor*, ImGuiMouseCursor_COUNT> systemCursors{};
    int32_t appliedCursor{-2};
    bool bAppliedBorderless{false};
    /** Where a moved borderless window goes when it leaves fullscreen; 0 for none. */
    SDL_DisplayID windowedDisplayAfterFullscreen{0};
    Core::Vector<char> imguiClipboardText{};
    void* clipboardOwner{nullptr};
};
} // Engine

#endif //WILL_ENGINE_WINDOW_HOST_H
