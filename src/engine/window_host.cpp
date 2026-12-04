//
// Created by William on 2026-11-28.
//

#include "window_host.h"

#include <algorithm>
#include <memory>

#include "core/memory/memory_manager.h"
#include "platform/clipboard.h"
#include "render/render_thread.h"
#include "utils/logging/log.h"

namespace Engine
{
static double DisplayRefreshPeriodUs(SDL_DisplayID display)
{
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
    if (!mode) { return 0.0; }
    if (mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0) {
        return 1e6 * static_cast<double>(mode->refresh_rate_denominator) / static_cast<double>(mode->refresh_rate_numerator);
    }
    return mode->refresh_rate > 0.0f ? 1e6 / static_cast<double>(mode->refresh_rate) : 0.0;
}

/**
 * SDL ignores a position change on a maximized window, so it is restored around the move.
 * The window shrinks to fit a smaller display.
 * @param window
 * @param display
 */
static void MoveWindowToDisplay(SDL_Window* window, SDL_DisplayID display)
{
    if (SDL_GetDisplayForWindow(window) == display) { return; }
    const bool bMaximized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
    if (bMaximized) {
        SDL_RestoreWindow(window);
        SDL_SyncWindow(window);
    }
    SDL_Rect usable{};
    int width = 0;
    int height = 0;
    int top = 0;
    int left = 0;
    int bottom = 0;
    int right = 0;
    if (SDL_GetDisplayUsableBounds(display, &usable) && SDL_GetWindowSize(window, &width, &height)) {
        SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right);
        const int maxWidth = usable.w - left - right;
        const int maxHeight = usable.h - top - bottom;
        if (width > maxWidth || height > maxHeight) {
            SDL_SetWindowSize(window, std::min(width, maxWidth), std::min(height, maxHeight));
            SDL_SyncWindow(window);
        }
    }
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SyncWindow(window);
    if (bMaximized) {
        SDL_MaximizeWindow(window);
        SDL_SyncWindow(window);
    }
}

/**
 * Windows keeps a background process from taking the foreground unless the raise is forced.
 * SDL's forced raise restores a maximized window, so it is maximized again after.
 * @param window
 */
static void BringWindowToFront(SDL_Window* window)
{
    const bool bMaximized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
    SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
    SDL_RaiseWindow(window);
    SDL_ResetHint(SDL_HINT_FORCE_RAISEWINDOW);
    if (bMaximized) { SDL_MaximizeWindow(window); }
}

void WindowHost::Create(Core::MemoryManager& memoryManager, bool bUnattended, bool bHeadless, int32_t& outWidth, int32_t& outHeight)
{
    SDL_DisplayID targetDisplay = SDL_GetPrimaryDisplay();
    SDL_WindowFlags extraFlags = SDL_WINDOW_MAXIMIZED;
    if (bUnattended) {
        // 1. Scripted runs render unattended
        // 2. Don't yank focus from the user
        // 3. Prefer a secondary monitor
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
        extraFlags = 0;
        int32_t displayCount = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&displayCount);
        if (displays != nullptr) {
            for (int32_t i = 0; i < displayCount; ++i) {
                if (displays[i] != targetDisplay) {
                    targetDisplay = displays[i];
                    break;
                }
            }
            SDL_free(displays);
        }
    }
    SDL_Rect rect;
    SDL_GetDisplayUsableBounds(targetDisplay, &rect);
    if (bHeadless) {
        extraFlags = SDL_WINDOW_HIDDEN;
        rect.w = 1280;
        rect.h = 720;
    }

    window = SDL_CreateWindow("Will Engine", rect.w, rect.h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | extraFlags);
    if (bUnattended) {
        SDL_SetWindowPosition(window, rect.x, rect.y);
    }
    if (!bHeadless) {
        SDL_ShowWindow(window);
    }
    outWidth = rect.w;
    outHeight = rect.h;
#ifdef _WIN32
    clipboardOwner = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#endif
    events = new(memoryManager.PersistentAllocRaw(sizeof(Core::ConcurrentQueue<WindowEvent>), Core::AllocTag::InputManager)) Core::ConcurrentQueue<WindowEvent>();
    engineThreadExitEvent = SDL_RegisterEvents(1);
    imguiClipboardText = Core::Vector<char>(&memoryManager.General(), Core::AllocTag::Editor);

    static constexpr Core::Array<SDL_SystemCursor, ImGuiMouseCursor_COUNT> IMGUI_TO_SDL_CURSOR{
        SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_EW_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE,
        SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_POINTER, SDL_SYSTEM_CURSOR_WAIT, SDL_SYSTEM_CURSOR_PROGRESS, SDL_SYSTEM_CURSOR_NOT_ALLOWED,
    };
    for (size_t i = 0; i < systemCursors.Size(); ++i) {
        systemCursors[i] = SDL_CreateSystemCursor(IMGUI_TO_SDL_CURSOR[i]);
    }
}

void WindowHost::Destroy()
{
    for (SDL_Cursor*& cursor : systemCursors) {
        SDL_DestroyCursor(cursor);
        cursor = nullptr;
    }
    std::destroy_at(events);
    events = nullptr;
    SDL_DestroyWindow(window);
    window = nullptr;
}

static void SetRenderDisplay(Render::RenderThread* renderThread, SDL_DisplayID display)
{
    void* monitor = SDL_GetPointerProperty(SDL_GetDisplayProperties(display), SDL_PROP_DISPLAY_WINDOWS_HMONITOR_POINTER, nullptr);
    renderThread->SetWindowDisplay(monitor, DisplayRefreshPeriodUs(display));
}

void WindowHost::PublishWindowDisplay(Render::RenderThread* renderThread)
{
    publishedDisplay = SDL_GetDisplayForWindow(window);
    SetRenderDisplay(renderThread, publishedDisplay);
}

void WindowHost::RunEventLoop(Render::RenderThread* renderThread)
{
    WindowEvent windowEvent{};
    SDL_Event& e = windowEvent.event;
    while (SDL_WaitEvent(&e)) {
        if (e.type == engineThreadExitEvent) { break; }
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) {
            publishedDisplay = static_cast<SDL_DisplayID>(e.window.data1);
            SetRenderDisplay(renderThread, publishedDisplay);
        }
        else if (e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED || e.type == SDL_EVENT_DISPLAY_REMOVED || e.type == SDL_EVENT_DISPLAY_ADDED) {
            SetRenderDisplay(renderThread, publishedDisplay);
        }
        windowEvent.text[0] = '\0';
        if (e.type == SDL_EVENT_TEXT_INPUT && e.text.text) { SDL_strlcpy(windowEvent.text, e.text.text, sizeof(windowEvent.text)); }
        else if (e.type == SDL_EVENT_TEXT_EDITING && e.edit.text) { SDL_strlcpy(windowEvent.text, e.edit.text, sizeof(windowEvent.text)); }
        events->enqueue(windowEvent);
    }
}

bool WindowHost::PollEvent(WindowEvent& out)
{
    if (!events->try_dequeue(out)) { return false; }
    if (out.event.type == SDL_EVENT_TEXT_INPUT) { out.event.text.text = out.text; }
    else if (out.event.type == SDL_EVENT_TEXT_EDITING) { out.event.edit.text = out.text; }
    return true;
}

void WindowHost::PostEngineThreadExit() const
{
    SDL_Event exitEvent{};
    exitEvent.type = engineThreadExitEvent;
    SDL_PushEvent(&exitEvent);
}

void WindowHost::SetRelativeMouse(bool bRelative)
{
    requests.bRelativeMouse.store(bRelative, std::memory_order_relaxed);
    RequestUpdate();
}

void WindowHost::SetCursor(int32_t cursor)
{
    if (requests.cursor.exchange(cursor, std::memory_order_relaxed) != cursor) { RequestUpdate(); }
}

void WindowHost::SetTextInput(bool bActive)
{
    requests.bTextInput.store(bActive, std::memory_order_relaxed);
    RequestUpdate();
}

void WindowHost::SetIme(int32_t x, int32_t y, int32_t lineHeight, bool bWantTextInput, bool bVisible)
{
    requests.imeX.store(x, std::memory_order_relaxed);
    requests.imeY.store(y, std::memory_order_relaxed);
    requests.imeLineHeight.store(lineHeight, std::memory_order_relaxed);
    requests.bImeTextInput.store(bWantTextInput, std::memory_order_relaxed);
    requests.bImeVisible.store(bVisible, std::memory_order_relaxed);
    RequestUpdate();
}

void WindowHost::SetBorderless(bool bBorderless)
{
    requests.bBorderless.store(bBorderless, std::memory_order_relaxed);
    RequestUpdate();
}

void WindowHost::MoveToDisplay(int32_t displayIndex)
{
    requests.displayIndex.store(displayIndex, std::memory_order_relaxed);
    RequestUpdate();
}

void WindowHost::LogDisplays()
{
    requests.bLogDisplays.store(true, std::memory_order_relaxed);
    RequestUpdate();
}

const char* WindowHost::ClipboardTextForImgui()
{
    imguiClipboardText.Clear();
    if (!Platform::GetClipboardText(clipboardOwner, imguiClipboardText)) { return nullptr; }
    imguiClipboardText.PushBack('\0');
    return imguiClipboardText.Data();
}

void WindowHost::RequestUpdate()
{
    SDL_RunOnMainThread(&WindowHost::ApplyRequests, this, false);
}

void WindowHost::ApplyRequests(void* userdata)
{
    static_cast<WindowHost*>(userdata)->Apply();
}

void WindowHost::Apply()
{
    const bool bRelativeMouse = requests.bRelativeMouse.load(std::memory_order_relaxed);
    if (SDL_GetWindowRelativeMouseMode(window) != bRelativeMouse) {
        SDL_SetWindowRelativeMouseMode(window, bRelativeMouse);
    }

    const bool bImeVisible = requests.bImeVisible.load(std::memory_order_relaxed);
    if (bImeVisible) {
        const SDL_Rect area{requests.imeX.load(std::memory_order_relaxed), requests.imeY.load(std::memory_order_relaxed), 1, requests.imeLineHeight.load(std::memory_order_relaxed)};
        SDL_SetTextInputArea(window, &area, 0);
    }
    const bool bTextInput = bImeVisible || requests.bTextInput.load(std::memory_order_relaxed) || requests.bImeTextInput.load(std::memory_order_relaxed);
    if (SDL_TextInputActive(window) != bTextInput) {
        if (bTextInput) {
            SDL_StartTextInput(window);
        }
        else {
            SDL_StopTextInput(window);
        }
    }

    if (requests.bLogDisplays.exchange(false, std::memory_order_relaxed)) {
        int displayCount = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&displayCount);
        const SDL_DisplayID windowDisplay = SDL_GetDisplayForWindow(window);
        for (int i = 0; i < displayCount; ++i) {
            const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(displays[i]);
            LOG_INFO(Engine, "Display {}: {} {}x{} {:.2f} Hz{}", i, SDL_GetDisplayName(displays[i]), mode ? mode->w : 0, mode ? mode->h : 0, mode ? mode->refresh_rate : 0.0f,
                     displays[i] == windowDisplay ? " (window)" : "");
        }
        SDL_free(displays);
    }

    // Before the mode, so a move and a mode change in one update land on the new display
    const int32_t displayIndex = requests.displayIndex.exchange(-1, std::memory_order_relaxed);
    if (displayIndex >= 0) {
        int displayCount = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&displayCount);
        if (displays && displayIndex < displayCount) {
            if (bAppliedBorderless) {
                // SDL moves a borderless window while fullscreen, but restores its old windowed position on leaving
                SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(displays[displayIndex]), SDL_WINDOWPOS_CENTERED_DISPLAY(displays[displayIndex]));
                SDL_SyncWindow(window);
                windowedDisplayAfterFullscreen = displays[displayIndex];
            }
            else {
                MoveWindowToDisplay(window, displays[displayIndex]);
            }
            BringWindowToFront(window);
        }
        else {
            LOG_WARN(Engine, "No display {}; {} connected", displayIndex, displayCount);
        }
        SDL_free(displays);
    }

    const bool bBorderless = requests.bBorderless.load(std::memory_order_relaxed);
    if (bBorderless != bAppliedBorderless) {
        bAppliedBorderless = bBorderless;
        SDL_SetWindowFullscreenMode(window, nullptr);
        SDL_SetWindowFullscreen(window, bBorderless);
        if (!bBorderless && windowedDisplayAfterFullscreen != 0) {
            SDL_SyncWindow(window);
            MoveWindowToDisplay(window, windowedDisplayAfterFullscreen);
        }
        if (!bBorderless) { windowedDisplayAfterFullscreen = 0; }
        BringWindowToFront(window);
    }

    const int32_t cursor = requests.cursor.load(std::memory_order_relaxed);
    if (cursor != appliedCursor) {
        appliedCursor = cursor;
        if (cursor < 0) {
            SDL_HideCursor();
        }
        else {
            SDL_Cursor* sdlCursor = systemCursors[static_cast<size_t>(cursor)];
            SDL_SetCursor(sdlCursor ? sdlCursor : systemCursors[ImGuiMouseCursor_Arrow]);
            SDL_ShowCursor();
        }
    }
}
} // Engine
