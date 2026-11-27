//
// Created by William on 2025-12-09.
//

#ifndef WILLENGINEV3_WILL_ENGINE_H
#define WILLENGINEV3_WILL_ENGINE_H
#include <atomic>
#include <memory>

#include <imgui.h>
#include <SDL3/SDL.h>
#include <enkiTS/src/TaskScheduler.h>

#include "render/interface/frame_sync.h"
#include "engine/include/game_interface.h"
#include "engine/editor/game_build.h"
#include "engine/launch/launch_args.h"
#include "engine/vsync_tick_pacer.h"
#include "engine/systems/system_graph.h"
#include "render/interface/render_interface.h"
#include "core/containers/array.h"
#include "core/containers/inline_path.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/memory/concurrent_queue_traits.h"
#include "core/memory/memory_manager.h"
#include "platform/crash_handler.h"
#include "platform/directory_watcher.h"
#include "platform/dll_loader.h"

namespace Utils
{
class Logger;
class CategoryLogger;
}

namespace Editor
{
class AssetGenerator;
struct AssetSourceCatalog;
}

namespace Audio
{
class AudioManager;
}

namespace Physics
{
class PhysicsWorld;
}

namespace Engine
{
class AssetManager;
}

namespace Engine
{
struct EngineState;
}

namespace Engine::MCP
{
class MCPServer;
}

namespace Assets
{
class AsyncAssetLoadManager;
}

namespace Engine
{
class InputManager;
class FramePacingMonitor;
}

namespace Core
{
class TimeManager;
}

namespace Render
{
class GPUDispatcher;
class RenderThread;
}

namespace Engine
{
inline constexpr Args::ArgDesc ARG_NO_REBAR = Args::BoolArg("no-rebar", "report no resizable BAR, forcing per frame data through the staged upload path");
inline constexpr Args::ArgDesc ARG_SYNCVAL = Args::BoolArg("syncval", "run synchronization validation in validation builds");
inline constexpr Args::ArgDesc ARG_GPU_MARKERS = Args::BoolArg("gpu-markers", "write AMD buffer markers per pass and per lighting dispatch, logged on device lost (WDEBUG builds)");
inline constexpr Args::ArgDesc ARG_UNATTENDED = Args::BoolArg("unattended", "open on a secondary monitor without taking focus, as --play does");
inline constexpr Args::ArgDesc ARG_HEADLESS = Args::BoolArg("headless", "no game window and no rendering: the render graph never runs and nothing presents; pipelines and asset loads still use the real device. Screenshots and pixel picks are refused");
inline constexpr Args::ArgDesc ARG_LOG_LEVEL = Args::StringArg("log-level", "", "runtime log level for every category from boot: trace, debug, info, warn, error, critical or off; `w.log_level` changes it live");
inline constexpr Args::ArgDesc ARG_ALWAYS_PARALLEL = Args::BoolArg("always-parallel", "dispatch every wave with more than one system, even one too cheap to be worth it, so systems in a wave always overlap");

static constexpr Core::Array<const char*, 64> TASK_THREAD_NAMES{
    "TaskThread0", "TaskThread1", "TaskThread2", "TaskThread3",
    "TaskThread4", "TaskThread5", "TaskThread6", "TaskThread7",
    "TaskThread8", "TaskThread9", "TaskThread10", "TaskThread11",
    "TaskThread12", "TaskThread13", "TaskThread14", "TaskThread15",
    "TaskThread16", "TaskThread17", "TaskThread18", "TaskThread19",
    "TaskThread20", "TaskThread21", "TaskThread22", "TaskThread23",
    "TaskThread24", "TaskThread25", "TaskThread26", "TaskThread27",
    "TaskThread28", "TaskThread29", "TaskThread30", "TaskThread31",
    "TaskThread32", "TaskThread33", "TaskThread34", "TaskThread35",
    "TaskThread36", "TaskThread37", "TaskThread38", "TaskThread39",
    "TaskThread40", "TaskThread41", "TaskThread42", "TaskThread43",
    "TaskThread44", "TaskThread45", "TaskThread46", "TaskThread47",
    "TaskThread48", "TaskThread49", "TaskThread50", "TaskThread51",
    "TaskThread52", "TaskThread53", "TaskThread54", "TaskThread55",
    "TaskThread56", "TaskThread57", "TaskThread58", "TaskThread59",
    "TaskThread60", "TaskThread61", "TaskThread62", "TaskThread63"
};

class WillEngine
{
public:
    WillEngine() = delete;

    explicit WillEngine(Platform::CrashHandler* crashHandler_);

    ~WillEngine();

    void Initialize(Utils::Logger* logger, Args::LaunchArgs* launchArgs);

    void Run();

    void PrepareImgui(ImDrawDataSnapshot* imguiSnapshot);

    void Cleanup();

private:
    /** The old Run body: the whole engine frame, on its own thread so the OS can block the main thread (window drags) without stalling it. */
    void EngineThreadMain();
    /** Wakes the main thread to apply windowRequests; any thread may call it. */
    void RequestWindowUpdate();
    /** Main thread only. SDL_MainThreadCallback with the WillEngine as userdata. */
    static void ApplyWindowRequests(void* userdata);
    void ApplyWindowSize(uint32_t width, uint32_t height);

    struct TickPacing
    {
        std::chrono::steady_clock::time_point nextFrameTime{};
        float gameWaitMs{0.0f};
        VsyncTickPacer vsyncPacer{};
        uint32_t pendingCatchUpTicks{0};
        bool bCarriedRenderSlot{false};
    };

    struct TickStart
    {
        int64_t tickStartUs{0};
        float tickDelta{-1.0f};
        bool bHaveRenderSlot{false};
        bool bCatchUpTick{false};
        bool bVsyncTicks{false};
    };

    /** Waits for this tick's release and picks its delta: one tick per vsync slot, with missed slots run first as catch-up ticks without PrepareFrame. */
    TickStart BeginTick(TickPacing& pacing);
    void EditorImgui();
#if WILL_EDITOR && !GAME_STATIC
    void HotReloadGame();
#endif
#if WILL_EDITOR
    void GenerateAssets(Core::Span<const char* const> paths, bool bRegenerateTextures);
    void ResolveAssetGenerateRecord(const Core::Path& output, bool bSuccess);
#endif

private: // Windowing
    struct WindowRequests
    {
        std::atomic<bool> bRelativeMouse{false};
        std::atomic<bool> bTextInput{false};
        std::atomic<bool> bImeTextInput{false};
        std::atomic<bool> bImeVisible{false};
        std::atomic<int32_t> imeX{0};
        std::atomic<int32_t> imeY{0};
        std::atomic<int32_t> imeLineHeight{0};
        /** ImGuiMouseCursor, -1 hides the OS cursor. */
        std::atomic<int32_t> cursor{0};
        std::atomic<bool> bBorderless{false};
    };

    struct WindowEvent
    {
        SDL_Event event;
        char text[64];
    };

    SDL_Window* window{};
    Core::ConcurrentQueue<WindowEvent>* windowEvents{};
    uint32_t engineThreadExitEvent{};
    WindowRequests windowRequests{};
    Core::Array<SDL_Cursor*, ImGuiMouseCursor_COUNT> systemCursors{};
    int32_t appliedCursor{-2};
    bool bAppliedBorderless{false};
    Core::Vector<char> imguiClipboardText{};
    bool bRequireSwapchainRecreate{false};
    bool bViewportChanged{false};
    std::chrono::steady_clock::time_point viewportChangedTime{};
    uint32_t sentViewportWidth{0};
    uint32_t sentViewportHeight{0};
    bool bMinimized{false};

private: // Main Systems
    Core::MemoryManager memoryManager;

#if LOGGING_ENABLED
    Utils::CategoryLogger* engineLogger{};
#endif
    enki::TaskScheduler* scheduler{};
    Render::RenderThread* renderThread{};
    Render::GPUDispatcher* gpuDispatcher{};
    Render::FrameSync* engineRenderSynchronization{};
    Audio::AudioManager* audioManager{};
#if WILL_EDITOR
    MCP::MCPServer* mcpServer{};
#endif

    Assets::AsyncAssetLoadManager* asyncAssetLoadManager{};
    AssetManager* assetManager{};
    MaterialManager* materialManager{};
    Physics::PhysicsWorld* physicsWorld{};
#if WILL_EDITOR
    Editor::AssetGenerator* assetGenerator{};
    Editor::AssetSourceCatalog* sourceCatalog{};
    bool bQuitPendingGeneration{false};
    bool bForceQuitRequested{false};
    bool bGenPipelineWakeSent{false};
#endif

private: // Subsystems
    Engine::InputManager* inputManager{};
    Core::TimeManager* timeManager{};
    Engine::FramePacingMonitor* framePacingMonitor{};
    bool bCursorHidden{false};

private: // Game DLL
#ifndef GAME_STATIC
    Platform::DllLoader gameDll{};
    Platform::DirectoryWatcher gameDllWatcher{};
#if WILL_EDITOR
    GameBuild gameBuild{};
#endif
#endif
    Platform::DirectoryWatcher shaderWatcher{};
#if WILL_EDITOR
    Platform::DirectoryWatcher sceneWatcher{};
    Platform::DirectoryWatcher materialWatcher{};
    Platform::DirectoryWatcher textMaterialWatcher{};
#endif
    Engine::GameAPI gameFunctions{};
    SystemGraph systemGraph{};
    EngineContext* engineContext{};
    EngineState* engineState{};

private:
    Platform::CrashHandler* crashHandler;

private: // Debugging
#if WILL_EDITOR
    bool bDrawImgui = true;
#else
    bool bDrawImgui = false;
#endif
    bool bLogRDG = false;

    // Cached tag stats, auto-refreshed every second when the Memory panel is open.
    static constexpr size_t kTagCount = static_cast<size_t>(Core::AllocTag::Count);
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedPersistentTags{};
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedGeneralTags{};
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedAssetsScratchTags{};
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedAssetsTags{};
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedPhysicsTags{};
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedRenderTags{};
    Core::Array<Core::TlsfAllocator::TagStats, kTagCount> cachedVulkanTags{};
    std::chrono::high_resolution_clock::time_point lastFrameAcquireTime;
    float lastFrameTimeMs = 0.0f;

};
}


#endif //WILLENGINEV3_WILL_ENGINE_H
