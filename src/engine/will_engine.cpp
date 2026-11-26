//
// Created by William on 2025-12-09.
//

#include "will_engine.h"

#include <cstring>
#include <mutex>
#include <thread>

#include <tracy/Tracy.hpp>
#include <SDL3/SDL.h>
#include <fmt/format.h>
#include <spdlog/spdlog.h>
#include <entt/entt.hpp>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_vulkan.h>
#include "meshoptimizer/src/meshoptimizer.h"

#include "asset_manager.h"
#include "engine_api.h"
#include "engine_lifecycle.h"
#include "engine_tick.h"
#include "resource_ids.h"
#include "engine/editor/playtest_system.h"
#include "engine/include/game_interface.h"
#include "engine/input/input_manager.h"
#include "engine/vsync_tick_pacer.h"
#include "components/component_registration.h"
#include "console/console.h"
#include "input/input_action_registry.h"
#include "input/input_resolve.h"
#include "input/input_rebinding.h"
#include "input_config.h"
#include "core/time/time_manager.h"
#include "core/time/frame_stamp.h"
#include "core/string_id_table.h"
#include "assets/async_asset_load_manager.h"
#include "audio/audio_manager.h"
#include "core/containers/arena_fixed_vector.h"
#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "core/memory/concurrent_queue_traits.h"
#include "utils/logging/engine_assert.h"
#include "utils/logging/category_logger.h"
#include "mcp/mcp_server.h"
#include "mcp/mcp_tools_engine.h"
#include "physics/physics_world.h"
#include "platform/clipboard.h"
#include "platform/file_utils.h"
#include "platform/paths.h"
#include "platform/thread_utils.h"
#include "platform/virtual_memory.h"
#include "profiles/profile_library.h"
#include "render/render_thread.h"
#include "render/gpu_dispatcher.h"
#include "render/resource_manager.h"
#include "render/pipelines/pipeline_manager.h"
#include "systems/scene_system.h"

#if WILL_EDITOR
#include "editor/asset-generation/asset_generator.h"
#include "editor/asset-generation/asset_source_catalog.h"
#include "editor/editor_widgets.h"
#include "engine/editor/editor_windows.h"
#endif

#if PROFILER_ENABLED
static constexpr int TRACY_ALLOC_CALLSTACK_DEPTH = 12;

void* operator new(std::size_t count)
{
    auto ptr = malloc(count);
    TracyAllocS(ptr, count, TRACY_ALLOC_CALLSTACK_DEPTH);
    return ptr;
}

void* operator new[](std::size_t count)
{
    auto ptr = malloc(count);
    TracyAllocS(ptr, count, TRACY_ALLOC_CALLSTACK_DEPTH);
    return ptr;
}

void* operator new(std::size_t count, std::align_val_t align)
{
    auto ptr = _aligned_malloc(count, static_cast<std::size_t>(align));
    TracyAllocS(ptr, count, TRACY_ALLOC_CALLSTACK_DEPTH);
    return ptr;
}

void* operator new[](std::size_t count, std::align_val_t align)
{
    auto ptr = _aligned_malloc(count, static_cast<std::size_t>(align));
    TracyAllocS(ptr, count, TRACY_ALLOC_CALLSTACK_DEPTH);
    return ptr;
}

void operator delete(void* ptr) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    free(ptr);
}

void operator delete[](void* ptr) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    free(ptr);
}

void operator delete(void* ptr, std::align_val_t) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    _aligned_free(ptr);
}

void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    _aligned_free(ptr);
}

void operator delete[](void* ptr, std::align_val_t) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    _aligned_free(ptr);
}

void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    TracyFreeS(ptr, TRACY_ALLOC_CALLSTACK_DEPTH);
    _aligned_free(ptr);
}

#endif
namespace Engine
{
static Core::MemoryManager* gMemory = nullptr;

static void* SdlMalloc(size_t size)
{
    return gMemory->GeneralAllocRaw(size, Core::AllocTag::SDL);
}

static void* SdlCalloc(size_t nmemb, size_t size)
{
    void* ptr = gMemory->GeneralAllocRaw(nmemb * size, Core::AllocTag::SDL);
    memset(ptr, 0, nmemb * size);
    return ptr;
}

static void* SdlRealloc(void* mem, size_t size)
{
    return gMemory->GeneralRealloc(mem, size, Core::AllocTag::SDL);
}

static void SdlFree(void* mem)
{
    gMemory->GeneralFree(mem);
}

static void* MeshoptAlloc(size_t size)
{
    return gMemory->AssetsScratch().Alloc(size, Core::AllocTag::Meshopt);
}

static void MeshoptFree(void* ptr)
{
    gMemory->AssetsScratch().Free(ptr);
}

static void* ImGuiAlloc(size_t size, void* userData)
{
    return static_cast<Core::MemoryManager*>(userData)->GeneralAllocRaw(size, Core::AllocTag::ImGui);
}

static void ImGuiFree(void* ptr, void* userData)
{
    static_cast<Core::MemoryManager*>(userData)->GeneralFree(ptr);
}

static SystemConditions CurrentSystemConditions(const EngineState* state)
{
    return {
        .bEditing = state->runMode == RunMode::Edit,
        .bRunning = state->runMode != RunMode::Edit,
        .bWorldRunning = IsPhysicsStepping(state),
        .bGameplay = state->inputContext == InputContext::Gameplay,
    };
}

static void SystemGraphDumpSink(EngineState* state, const char* line)
{
    Console::Print(state, line);
    LOG_INFO(Engine, "{}", line);
}

static void SystemGraphDotSink(const char* name, const char* dot, size_t size)
{
    const Core::Path outPath = Platform::GetVisualizationPath() / Core::InlineString<64>::Format("system_graph_%s.dot", name).c_str();
    Platform::WriteFile(outPath, dot, size);
    LOG_INFO(Engine, "System graph written to {}", outPath.c_str());
}

static void DumpMemoryBreakdown(Core::MemoryManager& memoryManager)
{
    struct PoolRef
    {
        const char* name;
        Core::TlsfAllocator& alloc;
    };
    const PoolRef pools[] = {
        {"Persistent", memoryManager.Persistent()},
        {"General", memoryManager.General()},
        {"AssetsScratch", memoryManager.AssetsScratch()},
        {"Assets", memoryManager.Assets()},
        {"Physics", memoryManager.Physics()},
        {"Render", memoryManager.Render()},
        {"Vulkan", memoryManager.Vulkan()},
    };
    constexpr float kToMB = 1.0f / (1024.0f * 1024.0f);
    constexpr auto tagCount = static_cast<size_t>(Core::AllocTag::Count);
    Core::Array<Core::TlsfAllocator::TagStats, tagCount> tags{};

    LOG_INFO(Engine, "[MemDump] ================ Memory Breakdown ================");
    for (const PoolRef& pool : pools) {
        const Core::TlsfAllocator::Stats s = pool.alloc.GetStats();
        LOG_INFO(Engine, "[MemDump] {}: used {:.2f} / {:.2f} MB, highwater {:.2f} MB, allocs {}", pool.name, s.usedBytes * kToMB, s.totalBytes * kToMB, s.highWaterBytes * kToMB, s.allocCount);
        pool.alloc.GetTagStats(tags.Data());
        for (size_t i = 0; i < tagCount; ++i) {
            if (tags[i].count == 0) { continue; }
            LOG_INFO(Engine, "[MemDump]     {}: {} allocs, {:.1f} KB", Core::AllocTagName(tags[i].tag), tags[i].count, static_cast<float>(tags[i].usedBytes) / 1024.0f);
        }
    }

    const Core::MemoryManager::Stats ms = memoryManager.GetStats();
    LOG_INFO(Engine, "[MemDump] Virtual: committed {:.2f} / reserved {:.2f} MB, {} reservations", ms.virtualMemory.committedBytes * kToMB, ms.virtualMemory.reservedBytes * kToMB, ms.virtualMemory.reservationCount);
    Core::Array<Core::VirtualMemoryManager::Reservation, Core::VirtualMemoryManager::MAX_RESERVATIONS> reservations{};
    const size_t reservationCount = memoryManager.Virtual().GetReservations(reservations.Data(), reservations.Size());
    for (size_t i = 0; i < reservationCount; ++i) {
        const auto& r = reservations[i];
        LOG_INFO(Engine, "[MemDump]     {} ({}): committed {:.2f} / reserved {:.2f} MB", r.name.c_str(), Core::AllocTagName(r.tag), r.committed * kToMB, r.reserved * kToMB);
    }

    LOG_INFO(Engine, "[MemDump] Device: {} allocs, {:.2f} MB", static_cast<size_t>(ms.deviceMemory.allocationCount), static_cast<float>(ms.deviceMemory.totalBytes) * kToMB);
}

WillEngine::WillEngine(Platform::CrashHandler* crashHandler_)
    : crashHandler(crashHandler_)
{}

WillEngine::~WillEngine() = default;

void WillEngine::Initialize(Utils::Logger* logger, Args::LaunchArgs* launchArgs)
{
    ZoneScoped;

#ifdef WDEBUG
    Core::VerifyStringLiteralTable();
#endif

#if WILL_EDITOR
    constexpr size_t ASSETS_SCRATCH_BUDGET = 4096ull * 1024 * 1024; // For baking
#else
    constexpr size_t ASSETS_SCRATCH_BUDGET = 512ull * 1024 * 1024;
#endif
    // The only things that alloc now are SDL startup, EnTT, and Tracy.
    memoryManager.Init({
        .persistentSize = 16ull * 1024 * 1024,
        .generalPoolSize = 32ull * 1024 * 1024,
        .generalPoolBudget = 512ull * 1024 * 1024,
        .generalGrowChunk = 32ull * 1024 * 1024,
        .assetsPoolSize = 16ull * 1024 * 1024,
        .assetsPoolBudget = 256ull * 1024 * 1024,
        .assetsGrowChunk = 16ull * 1024 * 1024,
        .assetsScratchPoolSize = 8ull * 1024 * 1024,
        .assetsScratchBudget = ASSETS_SCRATCH_BUDGET,
        .assetsScratchGrowChunk = 32ull * 1024 * 1024,
        .physicsPoolSize = 16ull * 1024 * 1024,
        .physicsPoolBudget = 256ull * 1024 * 1024,
        .physicsGrowChunk = 16ull * 1024 * 1024,
        .renderPoolSize = 8ull * 1024 * 1024,
        .renderPoolBudget = 256ull * 1024 * 1024,
        .renderGrowChunk = 8ull * 1024 * 1024,
        .vulkanPoolSize = 48ull * 1024 * 1024,
        .vulkanPoolBudget = 512ull * 1024 * 1024,
        .vulkanGrowChunk = 16ull * 1024 * 1024,
        .physicsTag = Core::AllocTag::Physics,
        .renderTag = Core::AllocTag::Render,
        .virtualMemory = Platform::GetVirtualMemoryOps(),
    });

#if LOGGING_ENABLED
    engineLogger = new(memoryManager.PersistentAllocRaw(sizeof(Utils::CategoryLogger), Core::AllocTag::EngineLogger)) Utils::CategoryLogger(memoryManager);
    engineLogger->Init(logger);
#endif

    Args::RegisterEngineArgs(*launchArgs);
#if LOGGING_ENABLED
    if (const char* logLevel = Args::GetString(*launchArgs, ARG_LOG_LEVEL); logLevel[0] != '\0' && !Utils::CategoryLogger::SetLevel(logLevel, nullptr)) {
        LOG_WARN(Engine, "Unknown --log-level '{}'", logLevel);
    }
#endif
    const bool bPlayRun = Args::Has(*launchArgs, ARG_PLAY);
    const bool bUnattendedWindow = bPlayRun || Args::GetBool(*launchArgs, ARG_UNATTENDED);

    tracy::SetThreadName("MainThread");
    Platform::SetThreadName("MainThread");

    //
    {
        ZoneScopedN("SchedulerInit");
        enki::TaskSchedulerConfig config;
        config.numTaskThreadsToCreate = glm::min(64u, enki::GetNumHardwareThreads() - 1);
        config.profilerCallbacks.threadStart = [](uint32_t threadNum_) {
            const char* name = TASK_THREAD_NAMES[threadNum_];
            tracy::SetThreadName(name);
            Platform::SetThreadName(name);
        };
        config.profilerCallbacks.waitForNewTaskSuspendStart = [](uint32_t) {};
        config.profilerCallbacks.waitForNewTaskSuspendStop = [](uint32_t) {};
        config.profilerCallbacks.waitForTaskCompleteStart = [](uint32_t) {};
        config.profilerCallbacks.waitForTaskCompleteStop = [](uint32_t) {};
        config.profilerCallbacks.waitForTaskCompleteSuspendStart = [](uint32_t) {};
        config.profilerCallbacks.waitForTaskCompleteSuspendStop = [](uint32_t) {};
        config.numExternalTaskThreads = 8;
        config.customAllocator.userData = &memoryManager;
        config.customAllocator.alloc = [](size_t align_, size_t size_, void* userData_, const char*, int) -> void* {
            return static_cast<Core::MemoryManager*>(userData_)->General().AlignedAlloc(size_, align_, Core::AllocTag::TaskScheduler);
        };
        config.customAllocator.free = [](void* ptr_, size_t, void* userData_, const char*, int) {
            static_cast<Core::MemoryManager*>(userData_)->General().AlignedFree(ptr_);
        };

        SPDLOG_INFO("Scheduler operating with {} threads.", config.numTaskThreadsToCreate + 1);
        scheduler = new(memoryManager.PersistentAllocRaw(sizeof(enki::TaskScheduler), Core::AllocTag::TaskScheduler)) enki::TaskScheduler();
        scheduler->Initialize(config);
        systemGraph.SetScheduler(scheduler);
        systemGraph.SetAlwaysParallel(Args::GetBool(*launchArgs, ARG_ALWAYS_PARALLEL));
    }


    int32_t w;
    int32_t h;

    //
    {
        ZoneScopedN("SDL_Init");
        gMemory = &memoryManager;
        SDL_SetMemoryFunctions(SdlMalloc, SdlCalloc, SdlRealloc, SdlFree);
        meshopt_setAllocator(MeshoptAlloc, MeshoptFree);
        Core::SetConcurrentQueueAllocator(&memoryManager.General(), Core::AllocTag::Queue);
        SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, WILL_ENGINE_ICON_ID_STRING);
        bool sdlInitSuccess = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD);
        if (!sdlInitSuccess) {
            SPDLOG_ERROR("SDL_Init failed: {}", SDL_GetError());
            exit(1);
        }


        SDL_DisplayID targetDisplay = SDL_GetPrimaryDisplay();
        SDL_WindowFlags extraFlags = SDL_WINDOW_MAXIMIZED;
        if (bUnattendedWindow) {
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
        const bool bHeadless = Args::GetBool(*launchArgs, ARG_HEADLESS);
        if (bHeadless) {
            extraFlags = SDL_WINDOW_HIDDEN;
            rect.w = 1280;
            rect.h = 720;
        }

        window = SDL_CreateWindow(
            "Will Engine",
            rect.w, rect.h,
            SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | extraFlags);

        if (bUnattendedWindow) {
            SDL_SetWindowPosition(window, rect.x, rect.y);
        }
        if (!bHeadless) {
            SDL_ShowWindow(window);
        }
        w = rect.w;
        h = rect.h;
#ifdef _WIN32
        Platform::SetClipboardOwner(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
#endif
        windowEvents = new(memoryManager.PersistentAllocRaw(sizeof(Core::ConcurrentQueue<WindowEvent>), Core::AllocTag::InputManager)) Core::ConcurrentQueue<WindowEvent>();
        engineThreadExitEvent = SDL_RegisterEvents(1);

        static constexpr Core::Array<SDL_SystemCursor, ImGuiMouseCursor_COUNT> IMGUI_TO_SDL_CURSOR{
            SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_EW_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE,
            SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_POINTER, SDL_SYSTEM_CURSOR_WAIT, SDL_SYSTEM_CURSOR_PROGRESS, SDL_SYSTEM_CURSOR_NOT_ALLOWED,
        };
        for (size_t i = 0; i < systemCursors.Size(); ++i) {
            systemCursors[i] = SDL_CreateSystemCursor(IMGUI_TO_SDL_CURSOR[i]);
        }
    }

    //
    {
        ZoneScopedN("Engine Context");
        engineContext = new(memoryManager.PersistentAllocRaw(sizeof(EngineContext), Core::AllocTag::EngineContext)) EngineContext();
        inputManager = new(memoryManager.PersistentAllocRaw(sizeof(Engine::InputManager), Core::AllocTag::InputManager)) Engine::InputManager(w, h);
        timeManager = new(memoryManager.PersistentAllocRaw(sizeof(Core::TimeManager), Core::AllocTag::TimeManager)) Core::TimeManager();
    }

    //
    {
        ZoneScopedN("CreateRenderThread");
        Render::VulkanContext::bForceNoREBAR = Args::GetBool(*launchArgs, ARG_NO_REBAR);
        Render::VulkanContext::bEnableSyncValidation = Args::GetBool(*launchArgs, ARG_SYNCVAL);
        Render::VulkanContext::bEnableGpuMarkers = Args::GetBool(*launchArgs, ARG_GPU_MARKERS);
        ImGui::SetAllocatorFunctions(ImGuiAlloc, ImGuiFree, &memoryManager);
        engineRenderSynchronization = new(memoryManager.PersistentAllocRaw(sizeof(Render::FrameSync), Core::AllocTag::FrameSync)) Render::FrameSync(memoryManager);
        renderThread = new(memoryManager.PersistentAllocRaw(sizeof(Render::RenderThread), Core::AllocTag::RenderThread)) Render::RenderThread(memoryManager, engineRenderSynchronization, scheduler, window, w, h);
        if (Args::GetBool(*launchArgs, ARG_HEADLESS)) {
            renderThread->DisableRendering();
            engineContext->frameStatus.bRenderingDisabled = true;
        }
        // Scripted runs read the editor layout but must not save theirs over it.
        if (bUnattendedWindow || Args::GetBool(*launchArgs, ARG_HEADLESS)) {
            ImGui::LoadIniSettingsFromDisk(ImGui::GetIO().IniFilename);
            ImGui::GetIO().IniFilename = nullptr;
        }
    }

    //
    {
        ZoneScopedN("CreateAssetLoadThread");
        gpuDispatcher = new(memoryManager.PersistentAllocRaw(sizeof(Render::GPUDispatcher), Core::AllocTag::RenderThread)) Render::GPUDispatcher(
            renderThread->GetVulkanContext(), scheduler);
        asyncAssetLoadManager = new(memoryManager.PersistentAllocRaw(sizeof(Assets::AsyncAssetLoadManager), Core::AllocTag::AsyncAssetLoadManager)) Assets::AsyncAssetLoadManager(
            memoryManager,
            renderThread->GetVulkanContext(),
            renderThread->GetResourceManager(),
            renderThread->GetPipelineManager(),
            renderThread->GetPipelineManager()->GetPipelineCache(),
            gpuDispatcher,
            scheduler);
        renderThread->InitializePipelineManager(gpuDispatcher);
    }

    //
    {
        ZoneScopedN("CreateAudioManager");
        audioManager = new(memoryManager.PersistentAllocRaw(sizeof(Audio::AudioManager), Core::AllocTag::AudioManager)) Audio::AudioManager(asyncAssetLoadManager);
    }

#if WILL_EDITOR
    //
    {
        ZoneScopedN("CreateMCPServer");
        mcpServer = new(memoryManager.PersistentAllocRaw(sizeof(MCP::MCPServer), Core::AllocTag::MCPServer)) MCP::MCPServer(memoryManager);
    }
#endif


    //
    {
        ZoneScopedN("CreateAssetManager");
        assetManager = new(memoryManager.PersistentAllocRaw(sizeof(AssetManager), Core::AllocTag::AssetManager)) AssetManager(
            memoryManager, engineContext, asyncAssetLoadManager, renderThread->GetResourceManager());
        materialManager = new(memoryManager.PersistentAllocRaw(sizeof(MaterialManager), Core::AllocTag::MaterialManager)) MaterialManager(memoryManager, engineContext, assetManager);
    }

    //
    {
        ZoneScopedN("CreatePhysicsWorld");
        physicsWorld = new(memoryManager.PhysicsAllocRaw(sizeof(Physics::PhysicsWorld), 64)) Physics::PhysicsWorld(memoryManager, scheduler);
    }


#if WILL_EDITOR
    //
    {
        ZoneScopedN("CreateModelGenerator");
        assetGenerator = new(memoryManager.PersistentAllocRaw(sizeof(Editor::AssetGenerator), Core::AllocTag::AssetGenerator)) Editor::AssetGenerator(
            memoryManager, renderThread->GetVulkanContext(), renderThread, gpuDispatcher, scheduler);
        sourceCatalog = new(memoryManager.PersistentAllocRaw(sizeof(Editor::AssetSourceCatalog), Core::AllocTag::AssetGenerator)) Editor::AssetSourceCatalog{};
        engineContext->requestAssetGenerateFn = [this](Core::Span<const char* const> paths, bool bRegenerateTextures) { GenerateAssets(paths, bRegenerateTextures); };
    }

    // Script-declared texture stub generate on startup with their declared id/name
    {
        ZoneScopedN("GenerateDeclaredTextures");
        for (const auto& pair : assetManager->GetTextureRegistry()) {
            const IAssetLoader::CachedTextureMetadata& desc = pair.value;
            if (!desc.bUngenerated) { continue; }
            auto header = Assets::ReadWTextureHeader(desc.source);
            if (!header || header->genSource[0] == '\0') {
                LOG_WARN(Asset, "Ungenerated texture '{}' has no gen_source; skipping", desc.name.c_str());
                continue;
            }
            const Core::Path sourcePath(Core::InlineString<512>::Format("%s/%s", desc.source.Parent().c_str(), header->genSource).c_str());
            if (!Platform::FileExists(sourcePath)) {
                LOG_WARN(Asset, "Ungenerated texture '{}' source missing: {}", desc.name.c_str(), sourcePath.c_str());
                continue;
            }
            assetGenerator->RequestTextureGenerateFromFile(sourcePath, desc.source, header->bGenMips, static_cast<DXGI_FORMAT>(header->genFormat), header->bGenFlipY);
            LOG_INFO(Asset, "Generating declared texture '{}' from {}", desc.name.c_str(), header->genSource);
        }
    }
#endif

    //
    {
        ZoneScopedN("InitializeEngineStateAndContext");
#if !WILL_EDITOR
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoKeyboard;
        bCursorHidden = true;
#endif
        if (bCursorHidden) {
            ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
        }
        else {
            ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
        }
        SDL_SetWindowRelativeMouseMode(window, bCursorHidden);
        windowRequests.bRelativeMouse.store(bCursorHidden, std::memory_order_relaxed);

        ImGui_ImplSDL3_SetMouseCaptureMode(ImGui_ImplSDL3_MouseCaptureMode_Disabled);
        SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE, "1");
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

        engineState = new(memoryManager.PersistentAllocRaw(sizeof(EngineState), Core::AllocTag::AssetGenerator)) EngineState(&memoryManager.General(), &memoryManager.Virtual());
        engineState->projectConfig = ReadProjectConfig();
#if WILL_EDITOR
        ReadEditorWindowConfig(engineState);
#endif
        engineState->launchArgs = launchArgs;
        engineState->lighting.aaConfig = engineState->projectConfig.aaConfig;
        if (!engineState->projectConfig.activeLightingProfile.IsEmpty()) {
            Profiles::LightingProfileBundle bundle = Profiles::CaptureLightingProfile(*engineState);
            if (Profiles::LoadLightingProfile(engineState->projectConfig.activeLightingProfile.c_str(), bundle)) {
                Profiles::ApplyLightingProfile(*engineState, bundle);
            }
        }
        if (!engineState->projectConfig.activePostProcessProfile.IsEmpty()) {
            Profiles::LoadPostProcessProfile(engineState->projectConfig.activePostProcessProfile.c_str(), engineState->lighting.postProcess);
        }

#if LOGGING_ENABLED
        engineContext->engineLogger = engineLogger;
#endif
        engineContext->windowContext.windowWidth = w;
        engineContext->windowContext.windowHeight = h;
        engineContext->windowContext.viewportWidth = w;
        engineContext->windowContext.viewportHeight = h;
        engineContext->windowContext.viewportOffsetX = 0;
        engineContext->windowContext.viewportOffsetY = 0;
        engineContext->services.assetManager = assetManager;
        engineContext->services.assetLoader = assetManager;
        engineContext->services.materialManager = materialManager;
        engineContext->services.materialStore = materialManager;
        engineContext->services.materialUploadDirty = materialManager->GetUploadDirty();
        engineContext->services.materialChangedDirty = materialManager->GetChangedDirty();
        engineContext->services.instanceStore = &engineState->instanceStore;
        engineContext->services.instanceRecords = engineState->instanceStore.GetRecords();
        engineContext->services.instanceWorldBounds = engineState->instanceStore.GetWorldBounds();
        engineContext->services.instanceBoundsChanges = engineState->instanceStore.GetBoundsChanges();
        engineContext->services.instanceDirty = engineState->instanceStore.GetDirty();
        engineContext->services.modelStore = &engineState->modelStore;
        engineContext->services.deformStore = &engineState->deformStore;
        engineContext->services.triLightStore = &engineState->triLightStore;
        engineContext->services.analyticLightStore = &engineState->analyticLightStore;
        engineContext->services.localShadowSelection = &engineState->localShadowSelection;
        engineContext->pipelineManager = renderThread->GetPipelineManager();
        engineContext->rendererStatistics = renderThread->GetStatisticsManager();
        engineContext->shownStamps = renderThread->GetShownStamps();
        engineContext->gpuDoneStamps = renderThread->GetGpuDoneStamps();
        engineContext->vsyncGrid = renderThread->GetVsyncGrid();
        MCP::RegisterEngineTools(engineState);
        RegisterEngineComponents(engineState->componentRegistry);
        RegisterEngineInputActions(engineState->input);
        Console::RegisterBuiltinCommands(engineState);
#if WILL_EDITOR
        Console::Register(engineState, Origin::Engine, "w.generate_blue_noise", "Regenerates assets/textures/blue_noise.wtexture (spatiotemporal blue noise atlas) if it is out of date; restart to load it",
                          [this](EngineContext*, EngineState* state, Core::Span<const char*>) {
                              assetGenerator->GenerateBlueNoiseTexture(Platform::GetAssetPath() / "textures/blue_noise.wtexture");
                              Console::Print(state, "  blue noise generated, restart to load it");
                          });
#if !GAME_STATIC
        RegisterGameBuildCommands(engineState, &gameBuild);
#endif
#endif
        engineContext->services.audioManager = audioManager;
        engineContext->services.physicsWorld = physicsWorld;
        engineContext->scheduler = scheduler;
        engineContext->systemGraph = &systemGraph;
        engineContext->gameApi = &gameFunctions;
        systemGraph.SetDumpSink(&SystemGraphDumpSink);
        systemGraph.SetDotSink(&SystemGraphDotSink);
        systemGraph.SetAllocator(&memoryManager.General());
        systemGraph.SetWaveArena(&engineContext->gameplayArena.Get());
        engineContext->memoryManager = &memoryManager;
        engineContext->gameplayArena = Core::VirtualArena(memoryManager.Virtual(), 64ull * 1024 * 1024, Core::AllocTag::ECS, "gameplay");
        engineContext->editorArena = Core::VirtualArena(memoryManager.Virtual(), 16ull * 1024 * 1024, Core::AllocTag::Editor, "editor");
        engineContext->setCursorHiddenFn = [this](bool hidden) {
            if (bCursorHidden == hidden) { return; }
            bCursorHidden = hidden;
            if (bCursorHidden) {
                ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
                ImGui::SetWindowFocus(nullptr);
            }
            else {
                ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
            }
            windowRequests.bRelativeMouse.store(bCursorHidden, std::memory_order_relaxed);
            RequestWindowUpdate();
        };
        engineContext->setTextInputActiveFn = [this](bool active) {
            windowRequests.bTextInput.store(active, std::memory_order_relaxed);
            RequestWindowUpdate();
        };
        engineContext->setClipboardTextFn = [](std::string_view text, const char* privateFormat) {
            return Platform::SetClipboardText(text, privateFormat);
        };
        engineContext->getClipboardTextFn = [](Core::Vector<char>& out, const char* privateFormat) {
            return Platform::GetClipboardText(out, privateFormat);
        };
        engineContext->hasClipboardTextFn = [](const char* privateFormat) { return Platform::HasClipboardText(privateFormat); };

        imguiClipboardText = Core::Vector<char>(&memoryManager.General(), Core::AllocTag::Editor);
        ImGuiPlatformIO& platformIo = ImGui::GetPlatformIO();
        platformIo.Platform_ClipboardUserData = this;
        platformIo.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { Platform::SetClipboardText(text); };
        platformIo.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* {
            auto* self = static_cast<WillEngine*>(ImGui::GetPlatformIO().Platform_ClipboardUserData);
            self->imguiClipboardText.Clear();
            if (!Platform::GetClipboardText(self->imguiClipboardText)) { return nullptr; }
            self->imguiClipboardText.PushBack('\0');
            return self->imguiClipboardText.Data();
        };
        platformIo.Platform_ImeUserData = this;
        platformIo.Platform_SetImeDataFn = [](ImGuiContext*, ImGuiViewport*, ImGuiPlatformImeData* data) {
            auto* self = static_cast<WillEngine*>(ImGui::GetPlatformIO().Platform_ImeUserData);
            WindowRequests& requests = self->windowRequests;
            requests.imeX.store(static_cast<int32_t>(data->InputPos.x), std::memory_order_relaxed);
            requests.imeY.store(static_cast<int32_t>(data->InputPos.y), std::memory_order_relaxed);
            requests.imeLineHeight.store(static_cast<int32_t>(data->InputLineHeight), std::memory_order_relaxed);
            requests.bImeTextInput.store(data->WantTextInput, std::memory_order_relaxed);
            requests.bImeVisible.store(data->WantVisible, std::memory_order_relaxed);
            self->RequestWindowUpdate();
        };
        engineContext->addImguiTextureFn = [](uint64_t imageView) -> uint64_t {
            VkDescriptorSet ds = ImGui_ImplVulkan_AddTexture(reinterpret_cast<VkImageView>(imageView), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            return reinterpret_cast<uint64_t>(ds);
        };
        engineContext->removeImguiTextureFn = [](uint64_t descriptorSet) {
            ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(descriptorSet));
        };
    }

    //
    {
        ZoneScopedN("PrepareGameFunctions");
#ifdef GAME_STATIC
        engineContext->bGameLoaded = true;
        gameFunctions.gameGetStateSize = &GameGetStateSize;
        gameFunctions.gameStartup = &GameStartup;
        gameFunctions.gameLoad = &GameLoad;
        gameFunctions.gameCollect = &GameCollect;
        gameFunctions.gamePrepareFrame = &GamePrepareFrame;
        gameFunctions.gameEndFrame = &GameEndFrame;
        gameFunctions.gameUnload = &GameUnload;
        gameFunctions.gameShutdown = &GameShutdown;
        gameFunctions.gameHotReloadSave = &GameHotReloadSave;
        gameFunctions.gameHotReloadLoad = &GameHotReloadLoad;
        gameFunctions.gameDrawGameplayWindow = &GameDrawGameplayWindow;
#else
        if (gameDll.Load("game.dll", "game_temp.dll")) {
            engineContext->bGameLoaded = true;
            gameFunctions.gameGetStateSize = gameDll.GetFunction<Engine::GameGetStateSizeFunc>("GameGetStateSize");
            gameFunctions.gameStartup = gameDll.GetFunction<Engine::GameStartUpFunc>("GameStartup");
            gameFunctions.gameLoad = gameDll.GetFunction<Engine::GameLoadFunc>("GameLoad");
            gameFunctions.gameCollect = gameDll.GetFunction<Engine::GameCollectFunc>("GameCollect");
            gameFunctions.gamePrepareFrame = gameDll.GetFunction<Engine::GamePrepareFrameFunc>("GamePrepareFrame");
            gameFunctions.gameEndFrame = gameDll.GetFunction<Engine::GameEndFrameFunc>("GameEndFrame");
            gameFunctions.gameUnload = gameDll.GetFunction<Engine::GameUnloadFunc>("GameUnload");
            gameFunctions.gameShutdown = gameDll.GetFunction<Engine::GameShutdownFunc>("GameShutdown");
            gameFunctions.gameHotReloadSave = gameDll.GetFunction<Engine::GameHotReloadSaveFunc>("GameHotReloadSave");
            gameFunctions.gameHotReloadLoad = gameDll.GetFunction<Engine::GameHotReloadLoadFunc>("GameHotReloadLoad");
            gameFunctions.gameDrawGameplayWindow = gameDll.GetFunction<Engine::GameDrawGameplayWindowFunc>("GameDrawGameplayWindow");
        }
        else {
            LOG_WARN(Engine, "game.dll failed to load; running with the stub game");
            gameFunctions.Stub();
        }
#endif

        engineContext->gameStateSize = gameFunctions.gameGetStateSize();
        if (engineContext->gameStateSize > 0) {
            engineContext->gameState = memoryManager.PersistentAllocRaw(engineContext->gameStateSize, Core::AllocTag::GameState);
        }

        engineState->registry.Bind(engineState, engineContext);
        systemGraph.SetRegistry(&engineState->registry);
        gameFunctions.gameStartup(engineContext, engineState);
    }

    CreateDefaultCameras(engineState);
    engineState->registry.CreateModulePools();
    ConnectEngineObservers(engineState->registry);
    LoadUIFont(engineContext, engineState);
    engineState->physics.layers = ReadPhysicsLayerConfig();
    ApplyPhysicsLayerConfig(*physicsWorld, engineState->physics.layers);
    gameFunctions.gameLoad(engineContext, engineState);
    Args::Validate(*launchArgs);
    if (Args::GetBool(*launchArgs, Args::ARG_HELP)) {
        Args::LogHelp(*launchArgs);
        engineState->requests.bRequestedQuit = true;
    }
    LoadStartupScene(engineContext, engineState);
    LoadAndApplyInputConfig(engineState->input, engineState->projectConfig);

#if WILL_EDITOR
#if !GAME_STATIC
    auto gameDirectory = Platform::GetExecutablePath();
    if (Platform::FileExists(gameDirectory)) {
        gameDllWatcher.Start(gameDirectory.c_str(), [&]() {
            if (!HoldGameReload(gameBuild)) { HotReloadGame(); }
        }, 2.0f, "game.dll");
    }
    else {
        SPDLOG_WARN("Game dll path not found.");
    }
#endif
    const Core::Path& scenesDirectory = Platform::GetScenePath();
    if (Platform::FileExists(scenesDirectory)) {
        sceneWatcher.Start(scenesDirectory.c_str(), [&]() {
            engineContext->rescan.bScenes = true;
        }, 0.2f, nullptr, Platform::WATCH_WRITES | Platform::WATCH_NAMES);
    }
    materialWatcher.Start(Platform::GetAssetPath().c_str(), [&]() {
        engineContext->rescan.bMaterials.store(true, std::memory_order_release);
    }, 0.2f, "*.wmaterial", Platform::WATCH_WRITES | Platform::WATCH_NAMES);
    textMaterialWatcher.Start(Platform::GetAssetPath().c_str(), [&]() {
        engineContext->rescan.bMaterials.store(true, std::memory_order_release);
    }, 0.2f, "*.wtextmaterial", Platform::WATCH_WRITES | Platform::WATCH_NAMES);
#endif
#ifdef WDEBUG
    auto shaderDirectory = Platform::GetShaderPath();
    if (Platform::FileExists(shaderDirectory)) {
        shaderWatcher.Start(shaderDirectory.c_str(), [&]() {
            if (Render::PipelineManager* pipelineManager = renderThread->GetPipelineManager()) {
                pipelineManager->RequestReload();
            }
        });
    }
    else {
        SPDLOG_WARN("Shader path not found.");
    }
#endif
}

#if WILL_EDITOR && !GAME_STATIC
void WillEngine::HotReloadGame()
{
    if (!gameDll.HasChanged()) { return; }
    HotReloadSave(engineContext, engineState);
    gameFunctions.gameHotReloadSave(engineContext, engineState);
    engineState->registry.Reset();
    MCP::ClearGameTools(engineState);
    ClearGameComponents(engineState->componentRegistry);
    ClearGameInputActions(engineState->input);
    Console::ClearGameCommands(engineState);
    Args::ClearGameArgs(*engineState->launchArgs);
    ClearGameToasts(engineContext);

    auto reloadResponse = gameDll.Reload();

    engineState->registry.CreateModulePools();
    ConnectEngineObservers(engineState->registry);

    switch (reloadResponse) {
        case Platform::DllLoadResponse::Loaded:
            Toast(engineContext, ToastLevel::Info, "game.dll hot-reloaded", 3.0f);
        // Fallthrough
        case Platform::DllLoadResponse::NoChanges:
            gameFunctions.gameGetStateSize = gameDll.GetFunction<Engine::GameGetStateSizeFunc>("GameGetStateSize");
            gameFunctions.gameStartup = gameDll.GetFunction<Engine::GameStartUpFunc>("GameStartup");
            gameFunctions.gameLoad = gameDll.GetFunction<Engine::GameLoadFunc>("GameLoad");
            gameFunctions.gameCollect = gameDll.GetFunction<Engine::GameCollectFunc>("GameCollect");
            gameFunctions.gamePrepareFrame = gameDll.GetFunction<Engine::GamePrepareFrameFunc>("GamePrepareFrame");
            gameFunctions.gameEndFrame = gameDll.GetFunction<Engine::GameEndFrameFunc>("GameEndFrame");
            gameFunctions.gameUnload = gameDll.GetFunction<Engine::GameUnloadFunc>("GameUnload");
            gameFunctions.gameShutdown = gameDll.GetFunction<Engine::GameShutdownFunc>("GameShutdown");
            gameFunctions.gameHotReloadSave = gameDll.GetFunction<Engine::GameHotReloadSaveFunc>("GameHotReloadSave");
            gameFunctions.gameHotReloadLoad = gameDll.GetFunction<Engine::GameHotReloadLoadFunc>("GameHotReloadLoad");
            gameFunctions.gameDrawGameplayWindow = gameDll.GetFunction<Engine::GameDrawGameplayWindowFunc>("GameDrawGameplayWindow");
            break;
        case Platform::DllLoadResponse::FailedToLoad:
            gameFunctions.Stub();
            Toast(engineContext, ToastLevel::Error, "game.dll failed to hot-reload; game systems are stubbed until the next good build", 0.0f);
            break;
    }

    engineContext->bGameLoaded = reloadResponse != Platform::DllLoadResponse::FailedToLoad;
    if (engineContext->bGameLoaded) {
        const size_t reloadedStateSize = gameFunctions.gameGetStateSize();
        ENGINE_ASSERT(Engine, reloadedStateSize == engineContext->gameStateSize, "GameState size changed across hot reload ({} -> {} bytes) - layout changed, full restart required", engineContext->gameStateSize, reloadedStateSize);
    }

    // Reconnect observers and restore snapshot; skips default scene load.
    gameFunctions.gameHotReloadLoad(engineContext, engineState);
    Args::Validate(*engineState->launchArgs);
    HotReloadRestore(engineContext, engineState);
    LoadAndApplyInputConfig(engineState->input, engineState->projectConfig);
}
#endif

#if WILL_EDITOR
static uint32_t PendingGenerationCount(const Editor::AssetGenerator* gen, bool bActiveOnly)
{
    if (bActiveOnly) {
        return gen->GetActiveModelGenerateCount() + gen->GetActiveTextureGenerateCount() + gen->GetActiveEnvironmentMapGenerateCount() + gen->GetActiveFontGenerateCount();
    }
    return gen->GetTotalModelGenerateCount() + gen->GetTotalTextureGenerateCount() + gen->GetTotalEnvironmentMapGenerateCount() + gen->GetTotalFontGenerateCount();
}

void WillEngine::GenerateAssets(Core::Span<const char* const> paths, const bool bRegenerateTextures)
{
    auto& records = engineContext->assetGenerateRecords;
    records.Clear();
    sourceCatalog->Scan(memoryManager);
    const uint64_t now = SDL_GetTicksNS();

    auto queue = [&](const Editor::AssetSourceEntry& entry) {
        if (records.IsFull()) {
            LOG_WARN(Asset, "generate request holds more than {} sources; {} skipped", MAX_ASSET_GENERATE_RECORDS, entry.sourcePath.c_str());
            return;
        }
        AssetGenerateRecord record{.source = entry.sourcePath, .kind = Editor::AssetSourceCatalog::KindName(entry.kind), .requestTicksNs = now};
        record.output = assetGenerator->RequestSourceGenerate(entry, !bRegenerateTextures);
        if (record.output.IsEmpty()) {
            record.rejectReason = "no output path";
        }
        records.PushBack(record);
    };

    for (const char* path : paths) {
        if (strcmp(path, "missing") == 0) {
            for (const Editor::AssetSourceEntry& entry : sourceCatalog->entries) {
                if (entry.state == Editor::AssetOutputState::Missing) { queue(entry); }
            }
            continue;
        }
        if (const Editor::AssetSourceEntry* entry = sourceCatalog->Find(path)) {
            queue(*entry);
            continue;
        }
        if (records.IsFull()) { continue; }
        const Core::Path asGiven{path};
        const bool bExists = Platform::FileExists(asGiven) || Platform::FileExists(Platform::GetAssetPath() / path);
        records.PushBack({.source = asGiven, .rejectReason = bExists ? "not a generatable source" : "not found", .requestTicksNs = now});
    }
    LOG_INFO(Asset, "generate request: {} records", records.Size());
}

void WillEngine::ResolveAssetGenerateRecord(const Core::Path& output, const bool bSuccess)
{
    bool bMatched = false;
    for (AssetGenerateRecord& record : engineContext->assetGenerateRecords) {
        if (record.rejectReason == nullptr && record.state == AssetGenerateState::Queued && record.output.View() == output.View()) {
            record.state = bSuccess ? AssetGenerateState::Done : AssetGenerateState::Failed;
            record.seconds = static_cast<double>(SDL_GetTicksNS() - record.requestTicksNs) / 1e9;
            if (!bSuccess) { Toast(engineContext, ToastLevel::Error, Core::InlineString<256>::Format("Asset generation failed: %s", output.c_str()).c_str(), 0.0f); }
            bMatched = true;
            break;
        }
    }
    if (!bMatched) { return; }
    uint32_t done = 0;
    uint32_t failed = 0;
    for (const AssetGenerateRecord& record : engineContext->assetGenerateRecords) {
        if (record.rejectReason != nullptr) { continue; }
        if (record.state == AssetGenerateState::Queued) { return; }
        done += record.state == AssetGenerateState::Done ? 1 : 0;
        failed += record.state == AssetGenerateState::Failed ? 1 : 0;
    }
    if (done + failed == 0) { return; }
    Toast(engineContext, failed > 0 ? ToastLevel::Warn : ToastLevel::Info, Core::InlineString<256>::Format("Asset generation finished: %u done, %u failed", done, failed).c_str());
}
#endif

void WillEngine::EditorImgui()
{
#if WILL_EDITOR
    ImGuiID dockspaceID = ImGui::GetID("My Dockspace");
    ImGuiViewport* viewport = ImGui::GetMainViewport();

    if (ImGui::DockBuilderGetNode(dockspaceID) == nullptr) {
        ImGui::DockBuilderAddNode(dockspaceID, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspaceID, viewport->Size);

        ImGuiID dockMain = dockspaceID;
        ImGuiID dockLeft = 0;
        // ImGuiID dockCenter;
        ImGui::DockBuilderSplitNode(dockspaceID, ImGuiDir_Left, 0.25f, &dockLeft, &dockMain);

        ImGui::DockBuilderDockWindow("Editor", dockLeft);
        ImGui::DockBuilderDockWindow("Log", dockLeft);

        ImGui::DockBuilderFinish(dockspaceID);
    }

    DrawEditorMenuBar(engineContext, engineState);
    ImGui::DockSpaceOverViewport(dockspaceID, viewport, ImGuiDockNodeFlags_PassthruCentralNode);

    ImGuiDockNode* centralNode = ImGui::DockBuilderGetCentralNode(dockspaceID);
    if (centralNode && !bMinimized) {
        auto newOffsetX = static_cast<uint32_t>(centralNode->Pos.x);
        auto newOffsetY = static_cast<uint32_t>(centralNode->Pos.y);
        auto newWidth = std::max(2u, static_cast<uint32_t>(centralNode->Size.x) & ~1u);
        auto newHeight = std::max(2u, static_cast<uint32_t>(centralNode->Size.y) & ~1u);

        WindowContext& wc = engineContext->windowContext;
        if (newOffsetX != wc.viewportOffsetX || newOffsetY != wc.viewportOffsetY ||
            newWidth != wc.viewportWidth || newHeight != wc.viewportHeight) {
            wc.viewportOffsetX = newOffsetX;
            wc.viewportOffsetY = newOffsetY;
            wc.viewportWidth = newWidth;
            wc.viewportHeight = newHeight;

            bViewportChanged = true;
        }
    }

    const uint32_t activeGeneration = PendingGenerationCount(assetGenerator, bForceQuitRequested);
    if (activeGeneration > 0) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos({vp->WorkPos.x + vp->WorkSize.x - 12.0f, vp->WorkPos.y + 12.0f}, ImGuiCond_Always, {1.0f, 0.0f});
        ImGui::SetNextWindowBgAlpha(0.65f);
        constexpr ImGuiWindowFlags overlayFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##GenerationIndicator", nullptr, overlayFlags)) {
            if (bForceQuitRequested) {
                ImGui::Text("Exiting - finishing %u in-flight bakes, new work refused", activeGeneration);
            }
            else if (bQuitPendingGeneration) {
                ImGui::Text("Generating assets (%u remaining) - exiting when finished", activeGeneration);
            }
            else {
                ImGui::Text("Generating assets (%u remaining)", activeGeneration);
            }
        }
        ImGui::End();
    }

    bool& bEditorWindowOpen = engineState->editor.windowOpen[EDITOR_WINDOW_EDITOR];
    const bool bEditorWindowBegun = bEditorWindowOpen;
    if (bEditorWindowBegun && ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_EDITOR].title, &bEditorWindowOpen)) {
#if !GAME_STATIC
        float gameDllTimeSinceReload = gameDllWatcher.GetTimeSinceLastTrigger();
        int gameDllSeconds = static_cast<int>(gameDllTimeSinceReload);
        if (gameDllSeconds < 60) {
            ImGui::Text("Game DLL: %ds since reload", gameDllSeconds);
        }
        else {
            ImGui::Text("Game DLL: >60s since reload");
        }
#endif

        float shaderTimeSinceReload = shaderWatcher.GetTimeSinceLastTrigger();
        int shaderSeconds = static_cast<int>(shaderTimeSinceReload);
        if (shaderSeconds < 60) {
            ImGui::Text("Shaders: %ds since reload", shaderSeconds);
        }
        else {
            ImGui::Text("Shaders: >60s since reload");
        }

        const WindowContext& wc = engineContext->windowContext;
        ImGui::Text("Viewport: %u x %u", wc.viewportWidth, wc.viewportHeight);
        //
        {
            if (ImGui::CollapsingHeader("Memory")) {
                static float refreshTimer = 1.0f; // triggers immediately on first open
                static int selectedPool = 0;

                if (ImGui::SmallButton("Dump To Log")) {
                    DumpMemoryBreakdown(memoryManager);
                }

                refreshTimer += ImGui::GetIO().DeltaTime;
                if (refreshTimer >= 1.0f) {
                    memoryManager.Persistent().GetTagStats(cachedPersistentTags.Data());
                    memoryManager.General().GetTagStats(cachedGeneralTags.Data());
                    memoryManager.AssetsScratch().GetTagStats(cachedAssetsScratchTags.Data());
                    memoryManager.Assets().GetTagStats(cachedAssetsTags.Data());
                    memoryManager.Physics().GetTagStats(cachedPhysicsTags.Data());
                    memoryManager.Render().GetTagStats(cachedRenderTags.Data());
                    memoryManager.Vulkan().GetTagStats(cachedVulkanTags.Data());
                    refreshTimer = 0.0f;
                }

                const Core::MemoryManager::Stats ms = memoryManager.GetStats();
                constexpr float kToMB = 1.0f / (1024.0f * 1024.0f);
                // Fixed x-offset so all bars align regardless of label length
                constexpr float kLabelX = 125.0f;

                // TLSF bar: green->yellow->red gradient based on fill fraction; overlay shows capacity; tooltip shows details
                auto drawMemBar = [&](const char* label, size_t usedBytes_, size_t totalBytes_, size_t allocCount_) {
                    const float fraction = totalBytes_ > 0 ? static_cast<float>(usedBytes_) / static_cast<float>(totalBytes_) : 0.0f;
                    const float r = fraction < 0.5f ? fraction * 2.0f : 1.0f;
                    const float g = fraction < 0.5f ? 1.0f : (1.0f - (fraction - 0.5f) * 2.0f);
                    const auto overlay = Core::InlineString<48>::Format("%.2f / %.0f MB",
                                                                        static_cast<float>(usedBytes_) * kToMB,
                                                                        static_cast<float>(totalBytes_) * kToMB);

                    ImGui::TextUnformatted(label);
                    ImGui::SameLine(kLabelX);
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(r, g, 0.0f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.12f, 0.12f, 1.0f));
                    ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), overlay.c_str());
                    ImGui::PopStyleColor(2);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%.3f / %.0f MB  (%zu allocs)",
                                          static_cast<float>(usedBytes_) * kToMB,
                                          static_cast<float>(totalBytes_) * kToMB,
                                          allocCount_);
                    }
                };

                auto drawGrowableBar = [&](const char* label, const Core::TlsfAllocator::Stats& s) {
                    const float fraction = s.totalBytes > 0 ? static_cast<float>(s.usedBytes) / static_cast<float>(s.totalBytes) : 0.0f;
                    const float r = fraction < 0.5f ? fraction * 2.0f : 1.0f;
                    const float g = fraction < 0.5f ? 1.0f : (1.0f - (fraction - 0.5f) * 2.0f);
                    const auto overlay = Core::InlineString<64>::Format("%.2f / %.0f cmt / %.0f MB",
                                                                        static_cast<float>(s.usedBytes) * kToMB,
                                                                        static_cast<float>(s.totalBytes) * kToMB,
                                                                        static_cast<float>(s.budgetBytes) * kToMB);

                    ImGui::TextUnformatted(label);
                    ImGui::SameLine(kLabelX);
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(r, g, 0.0f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.12f, 0.12f, 1.0f));
                    ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), overlay.c_str());
                    ImGui::PopStyleColor(2);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("used %.3f MB, committed %.0f MB, budget %.0f MB\npeak %.2f MB  (%zu allocs)",
                                          static_cast<float>(s.usedBytes) * kToMB,
                                          static_cast<float>(s.totalBytes) * kToMB,
                                          static_cast<float>(s.budgetBytes) * kToMB,
                                          static_cast<float>(s.highWaterBytes) * kToMB,
                                          s.allocCount);
                    }
                };

                const size_t heapUsed = ms.persistent.usedBytes + ms.general.usedBytes + ms.assetsScratch.usedBytes
                                        + ms.assets.usedBytes + ms.physics.usedBytes + ms.render.usedBytes + ms.vulkan.usedBytes;
                const size_t heapTotal = ms.persistent.totalBytes + ms.general.totalBytes + ms.assetsScratch.totalBytes
                                         + ms.assets.totalBytes + ms.physics.totalBytes + ms.render.totalBytes + ms.vulkan.totalBytes;
                const Core::VirtualMemoryManager::Stats vs = ms.virtualMemory;
                const size_t totalUsed = heapUsed + vs.committedBytes;
                const size_t totalAllocated = heapTotal + vs.committedBytes;

                ImGui::Text("Total  %.1f MB allocated   %.1f MB used", static_cast<float>(totalAllocated) * kToMB, static_cast<float>(totalUsed) * kToMB);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("heaps %.1f / %.1f MB\nvirtual %.1f MB committed / %.0f MB reserved",
                                      static_cast<float>(heapUsed) * kToMB, static_cast<float>(heapTotal) * kToMB,
                                      static_cast<float>(vs.committedBytes) * kToMB, static_cast<float>(vs.reservedBytes) * kToMB);
                }
                ImGui::Spacing();

                auto groupHeader = [&](const char* id, const char* title, size_t a, size_t b) {
                    const auto label = Core::InlineString<96>::Format("%s   %.1f / %.0f MB###%s", title, static_cast<float>(a) * kToMB, static_cast<float>(b) * kToMB, id);
                    return ImGui::CollapsingHeader(label.c_str());
                };

                if (groupHeader("memHeaps", "Heaps", heapUsed, heapTotal)) {
                    drawMemBar("Persistent", ms.persistent.usedBytes, ms.persistent.totalBytes, ms.persistent.allocCount);
                    drawMemBar("General", ms.general.usedBytes, ms.general.totalBytes, ms.general.allocCount);
                    drawGrowableBar("Assets", ms.assets);
                    drawGrowableBar("Assets Scratch", ms.assetsScratch);
                    drawMemBar("Physics", ms.physics.usedBytes, ms.physics.totalBytes, ms.physics.allocCount);
                    drawGrowableBar("Render", ms.render);
                    drawGrowableBar("Vulkan", ms.vulkan);

                    ImGui::Spacing();
                    struct PoolEntry
                    {
                        const char* name;
                        const Core::TlsfAllocator::TagStats* tags;
                    };
                    const PoolEntry pools[] = {
                        {"Persistent", cachedPersistentTags.Data()},
                        {"General", cachedGeneralTags.Data()},
                        {"Assets", cachedAssetsTags.Data()},
                        {"Assets Scratch", cachedAssetsScratchTags.Data()},
                        {"Physics", cachedPhysicsTags.Data()},
                        {"Render", cachedRenderTags.Data()},
                        {"Vulkan", cachedVulkanTags.Data()},
                    };
                    constexpr int kPoolCount = 7;

                    for (int i = 0; i < kPoolCount; ++i) {
                        if (i > 0) { ImGui::SameLine(); }
                        const bool sel = (selectedPool == i);
                        if (sel) { ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)); }
                        if (ImGui::SmallButton(pools[i].name)) { selectedPool = i; }
                        if (sel) { ImGui::PopStyleColor(); }
                    }

                    constexpr ImGuiTableFlags tagTableFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
                    if (ImGui::BeginTable("MemTagTable", 3, tagTableFlags)) {
                        ImGui::TableSetupColumn("Tag");
                        ImGui::TableSetupColumn("Allocs");
                        ImGui::TableSetupColumn("Used (KB)");
                        ImGui::TableHeadersRow();

                        const Core::TlsfAllocator::TagStats* tags = pools[selectedPool].tags;
                        for (size_t i = 0; i < kTagCount; ++i) {
                            const Core::TlsfAllocator::TagStats& t = tags[i];
                            if (t.count == 0) { continue; }
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextUnformatted(Core::AllocTagName(t.tag));
                            ImGui::TableSetColumnIndex(1);
                            ImGui::Text("%zu", t.count);
                            ImGui::TableSetColumnIndex(2);
                            ImGui::Text("%.1f", static_cast<float>(t.usedBytes) / 1024.0f);
                        }
                        ImGui::EndTable();
                    }
                }

                if (groupHeader("memVirtual", "Virtual", vs.committedBytes, vs.reservedBytes)) {
                    Core::Array<Core::VirtualMemoryManager::Reservation, Core::VirtualMemoryManager::MAX_RESERVATIONS> reservations{};
                    const size_t reservationCount = memoryManager.Virtual().GetReservations(reservations.Data(), reservations.Size());
                    Core::InlineVector<const Core::Arena*, 8> arenas;
                    for (Render::FrameBuffer& fb : engineRenderSynchronization->frameBuffers) { arenas.PushBack(&fb.frameArena.Get()); }
                    arenas.PushBack(&engineContext->gameplayArena.Get());
                    arenas.PushBack(&engineContext->editorArena.Get());
                    constexpr ImGuiTableFlags vmTableFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
                    if (reservationCount > 0 && ImGui::BeginTable("VirtualMemoryTable", 6, vmTableFlags)) {
                        ImGui::TableSetupColumn("Reservation");
                        ImGui::TableSetupColumn("Tag");
                        ImGui::TableSetupColumn("Used (MB)");
                        ImGui::TableSetupColumn("Peak (MB)");
                        ImGui::TableSetupColumn("Committed (MB)");
                        ImGui::TableSetupColumn("Reserved (MB)");
                        ImGui::TableHeadersRow();

                        for (size_t i = 0; i < reservationCount; ++i) {
                            const auto& r = reservations[i];
                            const Core::Arena* arena = nullptr;
                            for (const Core::Arena* a : arenas) {
                                if (a->Data() == r.base) {
                                    arena = a;
                                    break;
                                }
                            }
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextUnformatted(r.name.c_str());
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextUnformatted(Core::AllocTagName(r.tag));
                            ImGui::TableSetColumnIndex(2);
                            if (arena) { ImGui::Text("%.2f", static_cast<float>(arena->GetUsed()) * kToMB); }
                            else { ImGui::TextUnformatted("-"); }
                            ImGui::TableSetColumnIndex(3);
                            if (arena) { ImGui::Text("%.2f", static_cast<float>(arena->GetPeak()) * kToMB); }
                            else { ImGui::TextUnformatted("-"); }
                            ImGui::TableSetColumnIndex(4);
                            ImGui::Text("%.0f", static_cast<float>(r.committed) * kToMB);
                            ImGui::TableSetColumnIndex(5);
                            ImGui::Text("%.0f", static_cast<float>(r.reserved) * kToMB);
                        }
                        ImGui::EndTable();
                    }
                }

                ImGui::SeparatorText("Slot Stores");
                constexpr ImGuiTableFlags storeTableFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
                if (ImGui::BeginTable("SlotStoreTable", 7, storeTableFlags)) {
                    ImGui::TableSetupColumn("Store");
                    ImGui::TableSetupColumn("Used");
                    ImGui::TableSetupColumn("Watermark");
                    ImGui::TableSetupColumn("Capacity");
                    ImGui::TableSetupColumn("Free Spans");
                    ImGui::TableSetupColumn("Largest Run");
                    ImGui::TableSetupColumn("Pending Free");
                    ImGui::TableHeadersRow();

                    auto storeRow = [](const char* name, const Core::RangeAllocator::Stats& s, int64_t pendingFree) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(name);
                        ImGui::TableSetColumnIndex(1);
                        ImGui::Text("%u", s.used);
                        ImGui::TableSetColumnIndex(2);
                        ImGui::Text("%u", s.watermark);
                        ImGui::TableSetColumnIndex(3);
                        ImGui::Text("%u", s.capacity);
                        ImGui::TableSetColumnIndex(4);
                        ImGui::Text("%u", s.freeSpanCount);
                        ImGui::TableSetColumnIndex(5);
                        ImGui::Text("%u", s.largestFreeRun);
                        ImGui::TableSetColumnIndex(6);
                        if (pendingFree >= 0) { ImGui::Text("%lld", static_cast<long long>(pendingFree)); }
                        else { ImGui::TextUnformatted("-"); }
                    };
                    if (engineState->instanceStore.IsInitialized()) { storeRow("Instance", engineState->instanceStore.GetStats(), -1); }
                    if (engineState->modelStore.IsInitialized()) { storeRow("Model", engineState->modelStore.GetStats(), -1); }
                    if (engineState->analyticLightStore.IsInitialized()) { storeRow("Analytic Light", engineState->analyticLightStore.GetStats(), engineState->analyticLightStore.GetPendingFreeCount()); }
                    if (engineState->triLightStore.IsInitialized()) { storeRow("Tri Light", engineState->triLightStore.GetStats(), engineState->triLightStore.GetPendingFreeCount()); }
                    if (engineState->deformStore.IsInitialized()) {
                        storeRow("Deform Slot", engineState->deformStore.GetStats(), -1);
                        storeRow("Deform Vertex", engineState->deformStore.GetVertexStats(), engineState->deformStore.GetPendingFreeCount());
                    }
                    ImGui::EndTable();
                }
                if (engineState->deformStore.IsInitialized()) {
                    const Engine::DeformStore::FrameStats& deform = engineState->deformStore.GetFrameStats();
                    ImGui::Text("Deform  jobs %u   pose joints %u / %u   slots at %u versions %u", deform.jobs, deform.poseJoints, MAX_DEFORM_POSE_JOINTS, DEFORM_VERTEX_VERSIONS,
                                deform.multiVersionSlots);
                }
                ImGui::Text("Materials  resident %u / %u   definitions %u / %u",
                            materialManager->GetActiveMaterialCount(), Render::BINDLESS_MATERIAL_BUFFER_COUNT,
                            static_cast<uint32_t>(materialManager->GetMaterials().Size()), Engine::MAX_LOADED_MATERIALS);

                ImGui::SeparatorText("GPU");
                ImGui::Text("Device: %zu allocs / %.3f MB",
                            static_cast<size_t>(ms.deviceMemory.allocationCount),
                            static_cast<float>(ms.deviceMemory.totalBytes) * kToMB);

                ImGui::SeparatorText("VRAM Attribution"); {
                    static Render::VRAMReport vramSnapshot{};

                    if (ImGui::SmallButton("Refresh##vram")) {
                        renderThread->RequestVRAMReport();
                    } {
                        Render::VRAMReport fresh = renderThread->GetVRAMReport();
                        if (fresh.physicalTotal > 0) { vramSnapshot = fresh; }
                    }
                    const Render::VRAMReport& vram = vramSnapshot;
                    auto fmtMB = [](VkDeviceSize bytes) -> double { return static_cast<double>(bytes) / (1024.0 * 1024.0); };

                    double logicalLeafMB[Render::RENDER_CATEGORY_BIT_COUNT];
                    double logicalGroupMB[Render::RENDER_CATEGORY_GROUP_COUNT];
                    double physicalLeafMB[Render::RENDER_CATEGORY_BIT_COUNT];
                    double physicalGroupMB[Render::RENDER_CATEGORY_GROUP_COUNT];
                    for (uint32_t i = 0; i < Render::RENDER_CATEGORY_BIT_COUNT; ++i) {
                        logicalLeafMB[i] = fmtMB(vram.logical[i]);
                        physicalLeafMB[i] = fmtMB(vram.physicalExclusive[i]);
                    }
                    for (uint32_t g = 0; g < Render::RENDER_CATEGORY_GROUP_COUNT; ++g) {
                        logicalGroupMB[g] = fmtMB(vram.logicalGroup[g]);
                        physicalGroupMB[g] = fmtMB(vram.physicalExclusiveGroup[g]);
                    }

                    ImGui::Spacing();
                    ImGui::Text("Logical (pre-alias, declared demand) -- Total: %.2f MB", fmtMB(vram.logicalTotal));
                    Widgets::DrawCategoryGroupTree("##vram_logical_tree", logicalLeafMB, logicalGroupMB, fmtMB(vram.logicalTotal), "%.2f");

                    ImGui::Spacing();
                    ImGui::Text("Physical (post-alias, committed) -- Total: %.2f MB", fmtMB(vram.physicalTotal));
                    Widgets::DrawCategoryGroupTree("##vram_physical_tree", physicalLeafMB, physicalGroupMB, fmtMB(vram.physicalTotal), "%.2f");
                    if (vram.physicalSharedPoolBytes > 0) {
                        char sharedLabel[272] = "Shared [";
                        int written = static_cast<int>(strlen(sharedLabel));
                        const uint64_t mask = static_cast<uint64_t>(vram.sharedPoolCategories);
                        for (uint32_t i = 0; i < Render::RENDER_CATEGORY_BIT_COUNT; ++i) {
                            if (mask & (1ull << i)) {
                                written += snprintf(sharedLabel + written, sizeof(sharedLabel) - written, written > 8 ? ", %s" : "%s", Render::RENDER_CATEGORY_NAMES[i]);
                            }
                        }
                        snprintf(sharedLabel + written, sizeof(sharedLabel) - written, "]");
                        ImGui::Text("%s: %.2f MB", sharedLabel, fmtMB(vram.physicalSharedPoolBytes));
                    }
                }

                ImGui::SeparatorText("GPU Pass Timing"); {
                    static bool bFreezeGPUProfile = false;
                    static Render::GPUProfileSnapshot frozenGpuProfile{};

                    ImGui::Checkbox("Freeze##gpu_profile", &bFreezeGPUProfile);
                    if (!bFreezeGPUProfile) {
                        frozenGpuProfile = renderThread->GetRendererStatistics().gpuProfile;
                    }
                    const Render::GPUProfileSnapshot& profile = frozenGpuProfile;

                    double leafMs[Render::RENDER_CATEGORY_BIT_COUNT];
                    double groupMs[Render::RENDER_CATEGORY_GROUP_COUNT];
                    for (uint32_t i = 0; i < Render::RENDER_CATEGORY_BIT_COUNT; ++i) { leafMs[i] = profile.leafMs[i]; }
                    for (uint32_t g = 0; g < Render::RENDER_CATEGORY_GROUP_COUNT; ++g) { groupMs[g] = profile.groupMs[g]; }

                    ImGui::Spacing();
                    ImGui::Text("GPU Frame Time -- Span: %.3f ms, Pass Sum: %.3f ms", profile.spanMs, profile.totalMs);
                    Widgets::DrawCategoryGroupTree("##gpu_profile_tree", leafMs, groupMs, profile.totalMs, "%.3f");
                }
            }
        } // bMemoryOpen + outer block

        if (ImGui::CollapsingHeader("Asset Counts")) {
            ImGui::Text("Models:    %u", assetManager->GetActiveModelCount());
            ImGui::Text("Textures:  %u", assetManager->GetActiveTextureCount());
            ImGui::Text("Samplers:  %u", assetManager->GetActiveSamplerCount());
            ImGui::Text("Cubemaps:  %u", assetManager->GetActiveCubemapCount());
            ImGui::Text("Materials: %u", materialManager->GetActiveMaterialCount());
            bool verboseAsset = assetManager->bVerboseLogging.load(std::memory_order_relaxed);
            if (ImGui::Checkbox("Verbose Asset Logging", &verboseAsset)) {
                assetManager->bVerboseLogging.store(verboseAsset, std::memory_order_relaxed);
            }
            if (Render::PipelineManager* pipelineManager = renderThread->GetPipelineManager()) {
                bool verbosePipeline = pipelineManager->bVerbosePipelineLoading.load(std::memory_order_relaxed);
                if (ImGui::Checkbox("Verbose Pipeline Loading", &verbosePipeline)) {
                    pipelineManager->bVerbosePipelineLoading.store(verbosePipeline, std::memory_order_relaxed);
                }
            }
        }

        if (ImGui::Button("Log RDG")) {
            bLogRDG = true;
        }
        else {
            bLogRDG = false;
        }

        if (ImGui::CollapsingHeader("Renderer Statistics")) {
            const Render::RendererStatistics stats = renderThread->GetRendererStatistics();
            ImGui::Text("Visible Meshlets:            %u", stats.visibleMeshletCount);
            ImGui::Text("Culled Inst Frustum:         %u", stats.culledInstanceFrustum);
            ImGui::Text("Culled Inst Contribution:    %u", stats.culledInstanceContribution);
            ImGui::Text("Culled Inst Occlusion:       %u", stats.culledInstanceOcclusion);
            ImGui::Text("Culled Mlet Frustum:         %u", stats.culledMeshletFrustum);
            ImGui::Text("Culled Mlet Cone:            %u", stats.culledMeshletCone);
            ImGui::Text("Culled Mlet Contribution:    %u", stats.culledMeshletContribution);
            ImGui::Text("Culled Mlet Occlusion:       %u", stats.culledMeshletOcclusion);
            static constexpr const char* REGION_NAMES[8] = {"Opaque", "Opaque 2S", "Cutout", "Cutout 2S", "Deformed", "Deformed 2S", "Deformed Cut", "Deformed Cut 2S"};
            for (uint32_t r = 0; r < 8; r++) {
                ImGui::Text("Mlet %-11s drawn/expanded: %u / %u", REGION_NAMES[r], stats.meshletRegionVisible[r], stats.meshletRegionExpanded[r]);
            }
            ImGui::Text("Shading Dispatches:          %u", stats.shadingDispatches);
            ImGui::Text("Lighting Dispatches:         %u", stats.lightingDispatches);
            ImGui::Separator();
            ImGui::Text("Mesh Invocations:            %llu", stats.meshInvocations);
            ImGui::Text("Fragment Invocations:        %.2f M", static_cast<double>(stats.fragmentInvocations) / 1'000'000.0);
            ImGui::Text("Compute Invocations:         %.2f M", static_cast<double>(stats.computeInvocations) / 1'000'000.0);
        }
        renderThread->GetResourceManager()->debugReadback.Present();
    }

    bool fastMode = assetGenerator->GetFastMode();
    if (ImGui::Checkbox("Fast Mode##assetgen", &fastMode)) {
        assetGenerator->SetFastMode(fastMode);
    }
    if (ImGui::CollapsingHeader("Asset Generation")) {
        static bool bSourceCatalogScanned = false;
        if (!bSourceCatalogScanned) {
            sourceCatalog->Scan(memoryManager);
            bSourceCatalogScanned = true;
        }

        static bool bSkipModelTextures = true;

        auto requestGenerate = [this](const Editor::AssetSourceEntry& entry) { assetGenerator->RequestSourceGenerate(entry, bSkipModelTextures); };

        if (ImGui::Button("Rescan Sources")) {
            sourceCatalog->Scan(memoryManager);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(sourceCatalog->outdatedCount == 0);
        const auto regenLabel = Core::InlineString<64>::Format("Regenerate Outdated (%u)###regen_outdated", sourceCatalog->outdatedCount);
        if (ImGui::Button(regenLabel.c_str())) {
            for (const Editor::AssetSourceEntry& entry : sourceCatalog->entries) {
                if (entry.state != Editor::AssetOutputState::Current && entry.state != Editor::AssetOutputState::Missing && entry.kind != Editor::AssetSourceKind::Font) {
                    requestGenerate(entry);
                }
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Checkbox("Skip Existing Model Textures", &bSkipModelTextures);
        if (sourceCatalog->staleModelTextureCount > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "Old-format model textures on disk: %u", sourceCatalog->staleModelTextureCount);
            ImGui::SameLine();
            ImGui::TextDisabled("(regenerate their models; whatever remains is orphaned)");
        }

        const std::string_view assetRootView = Platform::GetAssetPath().View();
        auto drawSourceSection = [&](const char* title, Editor::AssetSourceKind kind, ImGuiTreeNodeFlags flags) {
            uint32_t count = 0;
            for (const Editor::AssetSourceEntry& entry : sourceCatalog->entries) {
                if (entry.kind == kind) {
                    count++;
                }
            }
            const auto header = Core::InlineString<64>::Format("%s (%u)###%s", title, count, title);
            if (!ImGui::TreeNodeEx(header.c_str(), flags)) {
                return;
            }
            ImGui::BeginDisabled(count == 0);
            if (ImGui::SmallButton("Generate All")) {
                for (const Editor::AssetSourceEntry& entry : sourceCatalog->entries) {
                    if (entry.kind == kind) {
                        requestGenerate(entry);
                    }
                }
            }
            ImGui::EndDisabled();
            for (const Editor::AssetSourceEntry& entry : sourceCatalog->entries) {
                if (entry.kind != kind) {
                    continue;
                }
                ImGui::PushID(&entry);
                if (ImGui::SmallButton("Generate")) {
                    requestGenerate(entry);
                }
                ImGui::SameLine();
                std::string_view label = entry.sourcePath.View();
                if (label.size() > assetRootView.size() && label.substr(0, assetRootView.size()) == assetRootView) {
                    label = label.substr(assetRootView.size() + 1);
                }
                ImGui::TextUnformatted(label.data(), label.data() + label.size());
                if (entry.bSkinned) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("skinned");
                }
                if (entry.state == Editor::AssetOutputState::Missing) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("not generated");
                }
                if (entry.state == Editor::AssetOutputState::Outdated || entry.state == Editor::AssetOutputState::OutdatedAndDerivativeContent) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "outdated");
                }
                if (entry.state == Editor::AssetOutputState::DerivativeContentOutdated || entry.state == Editor::AssetOutputState::OutdatedAndDerivativeContent) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "textures outdated");
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        };

        drawSourceSection("Models", Editor::AssetSourceKind::Model, ImGuiTreeNodeFlags_DefaultOpen);
        drawSourceSection("Textures", Editor::AssetSourceKind::Texture, ImGuiTreeNodeFlags_DefaultOpen);
        drawSourceSection("Environment Maps", Editor::AssetSourceKind::EnvironmentMap, ImGuiTreeNodeFlags_DefaultOpen);
        drawSourceSection("Fonts", Editor::AssetSourceKind::Font, ImGuiTreeNodeFlags_None);

        if (ImGui::Button("Generate Derived (BRDF LUT, SMAA, Blue Noise)")) {
            assetGenerator->GenerateBRDFLUT(Platform::GetAssetPath() / "textures/brdf_lut.wtexture");
            assetGenerator->GenerateSMAATextures(Platform::GetAssetPath() / "textures");
            assetGenerator->GenerateBlueNoiseTexture(Platform::GetAssetPath() / "textures/blue_noise.wtexture");
        }

        ImGui::SeparatorText("Skybox LOD:"); {
            static constexpr const char* kLODLabels[] = {"Specular 0", "Specular 1", "Specular 2", "Specular 3", "Diffuse"};
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##skybox_lod", kLODLabels[engineState->lighting.skyboxLOD])) {
                for (int i = 0; i < 5; ++i) {
                    const bool selected = engineState->lighting.skyboxLOD == i;
                    if (ImGui::Selectable(kLODLabels[i], selected)) {
                        engineState->lighting.skyboxLOD = i;
                    }
                }
                ImGui::EndCombo();
            }
        }

        ImGui::Separator();
        ImGui::Text("Generation Progress:");
        const auto& genProgresses = assetGenerator->GetModelGenerationProgresses();
        for (uint32_t i = 0; i < genProgresses.Size(); ++i) {
            const auto& genProgress = genProgresses[i];
            const auto genState = genProgress.loadingState.load(std::memory_order_acquire);
            const int32_t genValue = genProgress.value.load(std::memory_order_acquire);

            const char* stateLabel = "None";
            switch (genState) {
                case Editor::StaticModelGenerationProgress::LOADING_GLTF: stateLabel = "Loading GLTF";
                    break;
                case Editor::StaticModelGenerationProgress::WRITING_STATIC_MODEL: stateLabel = "Writing Model";
                    break;
                case Editor::StaticModelGenerationProgress::FAILED: stateLabel = "Failed";
                    break;
                case Editor::StaticModelGenerationProgress::SUCCESS: stateLabel = "Done";
                    break;
                default: break;
            }

            const std::string_view modelName = assetGenerator->GetModelGenerateSlotPath(i).Stem();
            if (modelName.empty()) {
                ImGui::Text("Slot %u: -", i);
            }
            else {
                ImGui::Text("Slot %u: %.*s", i, static_cast<int>(modelName.size()), modelName.data());
            }
            char overlay[32];
            snprintf(overlay, sizeof(overlay), "%s (%d%%)", stateLabel, genValue);
            ImGui::ProgressBar(static_cast<float>(genValue) / 100.0f, ImVec2(-1.0f, 0.0f), overlay);
        }

        ImGui::Separator();
        ImGui::Text("Active Generates:");
        ImGui::Text("  Models: %u (%u active)", assetGenerator->GetTotalModelGenerateCount(), assetGenerator->GetActiveModelGenerateCount());
        ImGui::Text("  Textures: %u (%u active)", assetGenerator->GetTotalTextureGenerateCount(), assetGenerator->GetActiveTextureGenerateCount());
        ImGui::Text("  Env Maps: %u (%u active)", assetGenerator->GetTotalEnvironmentMapGenerateCount(), assetGenerator->GetActiveEnvironmentMapGenerateCount());
        ImGui::Text("  Fonts: %u (%u active)", assetGenerator->GetTotalFontGenerateCount(), assetGenerator->GetActiveFontGenerateCount());
        ImGui::Text("Active Loads:");
        ImGui::Text("  Models: %u", asyncAssetLoadManager->GetActiveModelLoadCount());
        ImGui::Text("  Textures: %u", asyncAssetLoadManager->GetActiveTextureLoadCount());
    }
    if (bEditorWindowBegun) {
        ImGui::End();
    }
#endif
}

static void TickQuietFrames(EngineContext* ctx, EngineState* state)
{
    SystemRegistry registry{state->registry, AccessSet::EXCLUSIVE, nullptr, "TickQuietFrames"};
    int32_t& quiet = state->assetLoad.quietFrames;
    if (CountLoadingEntities(state, registry) > 0 || registry.Service<AssetManager>().HasPendingLoads() || ctx->frameStatus.bAssetGenerationPending) {
        quiet = 0;
    }
    else if (quiet < INT32_MAX) {
        quiet++;
    }
}

static double DisplayRefreshPeriodUs(SDL_Window* window)
{
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    if (!mode) { return 0.0; }
    if (mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0) {
        return 1e6 * static_cast<double>(mode->refresh_rate_denominator) / static_cast<double>(mode->refresh_rate_numerator);
    }
    return mode->refresh_rate > 0.0f ? 1e6 / static_cast<double>(mode->refresh_rate) : 0.0;
}

void WillEngine::Run()
{
    std::jthread engineThread([this] { EngineThreadMain(); });
    renderThread->SetRefreshHint(DisplayRefreshPeriodUs(window));
    WindowEvent windowEvent{};
    SDL_Event& e = windowEvent.event;
    while (SDL_WaitEvent(&e)) {
        if (e.type == engineThreadExitEvent) { break; }
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
            renderThread->SetRefreshHint(DisplayRefreshPeriodUs(window));
        }
        windowEvent.text[0] = '\0';
        if (e.type == SDL_EVENT_TEXT_INPUT && e.text.text) { SDL_strlcpy(windowEvent.text, e.text.text, sizeof(windowEvent.text)); }
        else if (e.type == SDL_EVENT_TEXT_EDITING && e.edit.text) { SDL_strlcpy(windowEvent.text, e.edit.text, sizeof(windowEvent.text)); }
        windowEvents->enqueue(windowEvent);
    }
}

void WillEngine::RequestWindowUpdate()
{
    SDL_RunOnMainThread(&WillEngine::ApplyWindowRequests, this, false);
}

void WillEngine::ApplyWindowRequests(void* userdata)
{
    auto* self = static_cast<WillEngine*>(userdata);
    WindowRequests& requests = self->windowRequests;
    SDL_Window* window = self->window;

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

    const WindowMode windowMode = requests.windowMode.load(std::memory_order_relaxed);
    if (windowMode != self->appliedWindowMode) {
        self->appliedWindowMode = windowMode;
        if (windowMode == WindowMode::Windowed) {
            SDL_SetWindowFullscreen(window, false);
        }
        else {
            const SDL_DisplayMode* exclusiveMode = windowMode == WindowMode::Exclusive ? SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(window)) : nullptr;
            SDL_SetWindowFullscreenMode(window, exclusiveMode);
            SDL_SetWindowFullscreen(window, true);
        }
    }

    const int32_t cursor = requests.cursor.load(std::memory_order_relaxed);
    if (cursor != self->appliedCursor) {
        self->appliedCursor = cursor;
        if (cursor < 0) {
            SDL_HideCursor();
        }
        else {
            SDL_Cursor* sdlCursor = self->systemCursors[static_cast<size_t>(cursor)];
            SDL_SetCursor(sdlCursor ? sdlCursor : self->systemCursors[ImGuiMouseCursor_Arrow]);
            SDL_ShowCursor();
        }
    }
}

void WillEngine::ApplyWindowSize(const uint32_t width, const uint32_t height)
{
    bRequireSwapchainRecreate = true;
    inputManager->UpdateWindowExtent(width, height);
    engineContext->windowContext.windowWidth = width;
    engineContext->windowContext.windowHeight = height;
#ifndef WILL_EDITOR
    // Viewport always equal window outside of editor
    bViewportChanged = true;
    engineContext->windowContext.viewportWidth = std::max(2u, width & ~1u);
    engineContext->windowContext.viewportHeight = std::max(2u, height & ~1u);
    engineContext->windowContext.viewportOffsetX = 0;
    engineContext->windowContext.viewportOffsetY = 0;
#endif
}

void WillEngine::EngineThreadMain()
{
    tracy::SetThreadName("EngineThread");
    Platform::SetThreadName("EngineThread");
    scheduler->RegisterExternalTaskThread();

    renderThread->Start();

#if WILL_EDITOR
    mcpServer->Start(Args::GetInt(*engineState->launchArgs, MCP::ARG_MCP_PORT), engineContext, engineState);
#endif

    timeManager->Reset();

    const auto startupTime = std::chrono::steady_clock::now();
    auto startupStreamQuietTime = startupTime;
    bool bStartupStreamActivitySeen = false;
    bool bStartupStreamLogged = false;
    uint32_t startupStreamQuietFrames = 0;

    WindowEvent windowEvent{};
    SDL_Event& e = windowEvent.event;
    auto nextFrameTime = std::chrono::steady_clock::now();
    auto lastHandoffTime = nextFrameTime;
    float gameWaitMs = 0.0f;
    float smoothedGameWorkMs = 0.0f;
    int64_t tickStartUs = 0;
    Engine::VsyncTickPacer vsyncPacer{};
    uint32_t pendingCatchUpTicks = 0;
    bool bCarriedRenderSlot = false;
    while (true) {
        ZoneScopedN("EngineFrame");

        if (!bStartupStreamLogged) {
            const uint32_t activeLoads = asyncAssetLoadManager->GetActiveModelLoadCount() + asyncAssetLoadManager->GetActiveProceduralModelLoadCount()
                                         + asyncAssetLoadManager->GetActiveTextureLoadCount() + asyncAssetLoadManager->GetActiveCubemapLoadCount()
                                         + asyncAssetLoadManager->GetActiveTextureArrayLoadCount() + asyncAssetLoadManager->GetActiveProceduralTextureLoadCount() + asyncAssetLoadManager->GetActivePhysicsColliderLoadCount()
                                         + asyncAssetLoadManager->GetActivePipelineLoadCount() + asyncAssetLoadManager->GetActiveAudioLoadCount();

            if (activeLoads > 0) {
                bStartupStreamActivitySeen = true;
                startupStreamQuietFrames = 0;
            }
            else if (bStartupStreamActivitySeen) {
                if (startupStreamQuietFrames == 0) { startupStreamQuietTime = std::chrono::steady_clock::now(); }
                startupStreamQuietFrames++;
                if (startupStreamQuietFrames >= 30) {
                    bStartupStreamLogged = true;
                    LOG_INFO(Engine, "Startup asset streaming complete in {:.3f}s", std::chrono::duration<double>(startupStreamQuietTime - startupTime).count());
                }
            }
        }
        //
        const int32_t frameLimit = engineState->playtest.frameLimit > 0 ? engineState->playtest.frameLimit : (engineState->projectConfig.bLimitFps ? engineState->projectConfig.frameLimitTarget : 0);
        const Render::VsyncGrid vsyncGrid = engineContext->vsyncGrid ? engineContext->vsyncGrid->Read() : Render::VsyncGrid{};
        const bool bVsyncTicks = vsyncGrid.bValid && frameLimit == 0;
        bool bHaveRenderSlot = false;
        bool bCatchUpTick = false;
        bool bCarriedTick = false;
        if (pendingCatchUpTicks > 0) {
            --pendingCatchUpTicks;
            bCatchUpTick = true;
        }
        else if (bCarriedRenderSlot) {
            bCarriedRenderSlot = false;
            bHaveRenderSlot = true;
            bCarriedTick = true;
        }
        else {
            ZoneScopedN("FramePacing");
            const auto waitStart = std::chrono::steady_clock::now();
            if (frameLimit > 0) {
                const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / static_cast<double>(frameLimit)));
                nextFrameTime += interval;
                const auto now = std::chrono::steady_clock::now();
                if (now < nextFrameTime) {
                    std::this_thread::sleep_until(nextFrameTime);
                }
                else {
                    nextFrameTime = now;
                }
            }
            else {
                nextFrameTime = std::chrono::steady_clock::now();
            }

            // Tick when render can take a snapshot or the next fixed physics step is due; the timestep-length fallback keeps housekeeping alive while render stalls.
            float waitSeconds = Physics::PHYSICS_TIMESTEP;
            if (!bVsyncTicks && IsPhysicsStepping(engineState) && engineState->physics.bEnabled) {
                const float untilStep = Physics::PHYSICS_TIMESTEP - engineState->physics.deltaTimeAccumulator;
                waitSeconds = untilStep > 0.0f ? std::min(untilStep, waitSeconds) : 0.0f;
            }
            if (waitSeconds > 0.0f) {
                bHaveRenderSlot = engineRenderSynchronization->gameFrames.AcquireFor(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>(waitSeconds)));
            }
            gameWaitMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count();
        }
        tickStartUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();

        // One tick per vsync slot. Slots this tick missed run first as catch-up ticks without PrepareFrame, so content time keeps to the display.
        float tickDelta = -1.0f;
        if (!bVsyncTicks) {
            vsyncPacer.Invalidate();
        }
        else {
            const auto period = static_cast<float>(vsyncGrid.periodUs * 1e-6);
            tickDelta = period;
            if (!bCatchUpTick && !bCarriedTick) {
                const uint32_t slots = vsyncPacer.SlotsSince(vsyncGrid, tickStartUs, bHaveRenderSlot);
                if (slots < 2) {
                    tickDelta = period * static_cast<float>(slots);
                }
                else {
                    // A render slot is kept for the real tick after the catch-ups; without one every slot is a catch-up
                    constexpr uint32_t MAX_CATCH_UP_TICKS = 3;
                    const uint32_t catchUps = std::min(bHaveRenderSlot ? slots - 1 : slots, MAX_CATCH_UP_TICKS);
                    pendingCatchUpTicks = catchUps - 1;
                    bCarriedRenderSlot = bHaveRenderSlot;
                    bHaveRenderSlot = false;
                    bCatchUpTick = true;
                }
            }
        }
        while (windowEvents->try_dequeue(windowEvent)) {
            if (e.type == SDL_EVENT_TEXT_INPUT) { e.text.text = windowEvent.text; }
            else if (e.type == SDL_EVENT_TEXT_EDITING) { e.edit.text = windowEvent.text; }
            ImGui_ImplSDL3_ProcessEvent(&e);
            switch (e.type) {
#if WILL_EDITOR
                case SDL_EVENT_QUIT:
                    // Second quit while waiting on generation
                    if (bQuitPendingGeneration && !bForceQuitRequested) {
                        bForceQuitRequested = true;
                        assetGenerator->BeginShutdown();
                        asyncAssetLoadManager->BeginShutdown();
                    }
                    break;
#endif
                case SDL_EVENT_WINDOW_MINIMIZED:
                    bMinimized = true;
                    bRequireSwapchainRecreate = true;
                    break;
                case SDL_EVENT_WINDOW_RESTORED:
                    bMinimized = false;
                    bRequireSwapchainRecreate = true;
                    break;
                case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
                    bRequireSwapchainRecreate = true;
                    break;
                default:
                    break;
            }

            inputManager->ProcessEvent(e);
        } {
            int32_t windowWidth = 0;
            int32_t windowHeight = 0;
            SDL_GetWindowSize(window, &windowWidth, &windowHeight);
            if (!bMinimized && windowWidth > 0 && windowHeight > 0
                && (static_cast<uint32_t>(windowWidth) != engineContext->windowContext.windowWidth || static_cast<uint32_t>(windowHeight) != engineContext->windowContext.windowHeight)) {
                ApplyWindowSize(static_cast<uint32_t>(windowWidth), static_cast<uint32_t>(windowHeight));
            }
        }

#if WILL_EDITOR
        if (inputManager->IsQuitRequested() && !engineState->editor.bQuitConfirmed && (!engineState->editor.modifiedScenes.IsEmpty() || materialManager->GetUnsavedMaterials().Size() > 0)) {
            inputManager->ClearQuitRequest();
            engineState->editor.bQuitPromptRequested = true;
        }
#endif
        if (engineState->requests.bCycleWindowMode) {
            engineState->requests.bCycleWindowMode = false;
            const WindowMode current = windowRequests.windowMode.load(std::memory_order_relaxed);
            const WindowMode next = current == WindowMode::Windowed ? WindowMode::Borderless : current == WindowMode::Borderless ? WindowMode::Exclusive : WindowMode::Windowed;
            windowRequests.windowMode.store(next, std::memory_order_relaxed);
            LOG_INFO(Engine, "Window mode: {}", next == WindowMode::Windowed ? "windowed" : next == WindowMode::Borderless ? "borderless fullscreen" : "exclusive fullscreen");
            RequestWindowUpdate();
        }
        if (inputManager->IsQuitRequested() || renderThread->IsShutdownRequestedByRender() || engineState->requests.bRequestedQuit) {
#if WILL_EDITOR
            bQuitPendingGeneration = PendingGenerationCount(assetGenerator, bForceQuitRequested) > 0 && !renderThread->IsShutdownRequestedByRender();
            if (!bQuitPendingGeneration) {
                break;
            }
#else
            break;
#endif
        }

        audioManager->Update();

        inputManager->UpdateFocus(SDL_GetWindowFlags(window));
        timeManager->UpdateGame(tickDelta);
        Core::gGameFrame.store(timeManager->GetTime().frameCount, std::memory_order_relaxed);


#if !GAME_STATIC
        gameDllWatcher.Poll();
#if WILL_EDITOR
        if (PollGameBuild(engineContext, engineState, gameBuild)) {
            if (gameDll.HasChanged()) { HotReloadGame(); }
            else { Toast(engineContext, ToastLevel::Info, "game.dll is up to date; nothing to reload", 3.0f); }
        }
#endif
#endif
#if WILL_EDITOR
        sceneWatcher.Poll();
        materialWatcher.Poll();
        textMaterialWatcher.Poll();
#endif
        shaderWatcher.Poll();
        if (Render::PipelineManager* pipelineManager = renderThread->GetPipelineManager()) {
            constexpr uint32_t RELOAD_TOAST_QUIET_FRAMES = 30;
            static uint32_t reloadedSinceToast = 0;
            static uint32_t reloadQuietFrames = 0;
            StringID failedPipeline{};
            while (pipelineManager->TryDequeueFailedPipeline(failedPipeline)) {
                Toast(engineContext, ToastLevel::Error, Core::InlineString<256>::Format("Pipeline '%s' failed to load; the previous version stays active", failedPipeline.ToString()).c_str(), 0.0f);
            }
            StringID reloadedPipeline{};
            ++reloadQuietFrames;
            while (pipelineManager->TryDequeueReloadedPipeline(reloadedPipeline)) {
                ++reloadedSinceToast;
                reloadQuietFrames = 0;
                if (reloadedPipeline == "emissive_tri_lights"_sid) {
                    engineState->triLightStore.MarkAllDirty();
                    continue;
                }
                const Assets::TextureID reloadedTextureId{reloadedPipeline.id};
                if (!assetManager->IsTextureLoaded(reloadedTextureId) || engineState->assetLoad.pendingHotReloadTextureIds.IsFull()) { continue; }
                engineState->assetLoad.pendingHotReloadTextureIds.PushBack(reloadedTextureId);
            }
            if (reloadedSinceToast > 0 && reloadQuietFrames >= RELOAD_TOAST_QUIET_FRAMES) {
                Toast(engineContext, ToastLevel::Info, Core::InlineString<256>::Format("Reloaded %u pipeline%s", reloadedSinceToast, reloadedSinceToast == 1 ? "" : "s").c_str(), 3.0f);
                reloadedSinceToast = 0;
            }
        } {
            constexpr uint32_t SCREENSHOT_TOAST_QUIET_FRAMES = 15;
            static uint32_t savedSinceToast = 0;
            static uint32_t screenshotQuietFrames = 0;
            static Core::Path lastScreenshot{};
            ++screenshotQuietFrames;
            static uint32_t failedSinceToast = 0;
            static Core::Path lastFailed{};
            Render::RenderScreenCapture::ScreenshotResult screenshot{};
            while (renderThread->TryDequeueScreenshotResult(screenshot)) {
                screenshotQuietFrames = 0;
                if (!screenshot.bSuccess) {
                    ++failedSinceToast;
                    lastFailed = screenshot.path;
                    continue;
                }
                ++savedSinceToast;
                lastScreenshot = screenshot.path;
            }
            if (failedSinceToast > 0 && screenshotQuietFrames >= SCREENSHOT_TOAST_QUIET_FRAMES) {
                Toast(engineContext, ToastLevel::Error, Core::InlineString<256>::Format("%u screenshot%s failed to write, last: %s", failedSinceToast, failedSinceToast == 1 ? "" : "s", lastFailed.c_str()).c_str(), 0.0f);
                failedSinceToast = 0;
            }
            if (savedSinceToast > 0 && screenshotQuietFrames >= SCREENSHOT_TOAST_QUIET_FRAMES) {
                const Core::Path reveal = lastScreenshot;
                Toast(engineContext, Origin::Engine, ToastDesc{
                          .level = ToastLevel::Info,
                          .text = savedSinceToast == 1 ? Core::InlineString<256>::Format("Screenshot saved: %s", reveal.c_str()) : Core::InlineString<256>::Format("%u screenshots saved, last: %s", savedSinceToast, reveal.c_str()),
                          .seconds = 6.0f,
                          .actionLabel = Core::InlineString<32>("Show in folder"),
                          .action = [reveal](EngineContext*, EngineState*, SystemRegistry&) { Platform::RevealInFileExplorer(reveal); },
                      });
                savedSinceToast = 0;
            }
        }

        assetManager->ResolveLoads(*engineRenderSynchronization->GetCurrentFrameBuffer());
        assetManager->KickOffRetires();
        assetManager->ResolveUnloads();
        TickQuietFrames(engineContext, engineState); {
            constexpr uint32_t SCRATCH_RELEASE_QUIET_FRAMES = 120;
            const uint32_t activeScratchLoads = asyncAssetLoadManager->GetActiveModelLoadCount() + asyncAssetLoadManager->GetActiveProceduralModelLoadCount()
                                                + asyncAssetLoadManager->GetActiveTextureLoadCount() + asyncAssetLoadManager->GetActiveCubemapLoadCount()
                                                + asyncAssetLoadManager->GetActiveTextureArrayLoadCount() + asyncAssetLoadManager->GetActivePhysicsColliderLoadCount();
            static uint32_t scratchQuietFrames = 0;
            if (activeScratchLoads > 0) {
                scratchQuietFrames = 0;
            }
            else if (scratchQuietFrames <= SCRATCH_RELEASE_QUIET_FRAMES) {
                scratchQuietFrames++;
            }
            if (scratchQuietFrames >= SCRATCH_RELEASE_QUIET_FRAMES) {
                memoryManager.AssetsScratch().ReleaseEmptyChunks();
            }
        }
#if WILL_EDITOR
        bool bTextureGenerated = false;
        //
        {
            Editor::ModelGenerateComplete modelComplete{};
            while (assetGenerator->TryDequeueModelGenerateComplete(modelComplete)) {
                engineContext->rescan.bResources = true;
                ResolveAssetGenerateRecord(modelComplete.outputPath, modelComplete.success);
            }
            Editor::FontGenerateComplete fontComplete{};
            while (assetGenerator->TryDequeueFontGenerateComplete(fontComplete)) {
                engineContext->rescan.bResources = true;
                ResolveAssetGenerateRecord(fontComplete.outputPath, fontComplete.success);
            }
            Editor::TextureGenerateComplete textureComplete{};
            while (assetGenerator->TryDequeueTextureGenerateComplete(textureComplete)) {
                engineContext->rescan.bResources = true;
                bTextureGenerated = true;
                ResolveAssetGenerateRecord(textureComplete.outputPath, textureComplete.success);
            }
            Editor::EnvironmentMapGenerateComplete envMapComplete{};
            while (assetGenerator->TryDequeueCubemapGenerateComplete(envMapComplete)) {
                engineContext->rescan.bResources = true;
                ResolveAssetGenerateRecord(envMapComplete.outputPath, envMapComplete.success);
            }

            if (engineContext->IsProbeAssemblePending()) {
                Engine::ProbeAssembleStaging& probeReq = engineContext->probeAssemble;
                assetGenerator->RequestProbeAssemble(probeReq.faces, probeReq.captureSize, probeReq.targetResolution, probeReq.outputPath, probeReq.probeId, probeReq.snapshot, probeReq.radianceScale);
                probeReq.bPending.store(false, std::memory_order_release);
            }
        }
        materialManager->Scan();
        Core::InlineVector<StringID, 8> loadedSceneIds;
        for (const RuntimeSceneMetadata& scene : engineState->editor.loadedScenes) {
            loadedSceneIds.PushBack(scene.sceneId);
        }
        assetManager->Scan(loadedSceneIds);
        if (bTextureGenerated) {
            materialManager->ResolveMissingTextures();
        }

        const auto queueHotReloads = [this](auto& pending, auto changed, const char* kind) {
            for (const auto& id : changed) {
                if (pending.IsFull()) {
                    Toast(engineContext, ToastLevel::Warn, Core::InlineString<256>::Format("More than %zu %s changed at once; the rest will not hot reload", static_cast<size_t>(pending.GetCapacity()), kind).c_str(), 8.0f);
                    break;
                }
                pending.PushBack(id);
            }
        };
        queueHotReloads(engineState->assetLoad.pendingHotReloadModelIds, assetManager->GetChangedModelIds(), "models");
        queueHotReloads(engineState->assetLoad.pendingHotReloadFontIds, assetManager->GetChangedFontIds(), "fonts");
        queueHotReloads(engineState->assetLoad.pendingHotReloadTextureIds, assetManager->GetChangedTextureIds(), "textures");
        queueHotReloads(engineState->assetLoad.pendingHotReloadEnvironmentMapIds, assetManager->GetChangedEnvironmentMapIds(), "environment maps");
        for (const Assets::TextureArrayID& id : assetManager->GetChangedTextureArrayIds()) {
            assetManager->ReloadTextureArray(id);
        }
#endif

        engineContext->bImguiKeyboardCaptured = ImGui::GetIO().WantCaptureKeyboard;
        engineContext->bImguiMouseCaptured = ImGui::GetIO().WantCaptureMouse;
        engineContext->bImGuiWantsTextInput = ImGui::GetIO().WantTextInput;
        engineContext->frameStatus.bScreenshotInFlight = renderThread->IsScreenshotInFlight();
        if (!engineContext->frameStatus.bEmissiveLightsPipelineReady) {
            engineContext->frameStatus.bEmissiveLightsPipelineReady = renderThread->GetPipelineManager()->IsCategoryReady(Render::PipelineCategory::EmissiveLights);
        }
        engineContext->publishedTimeFrame.Publish(timeManager->GetTime());
        engineState->timeFrame = &timeManager->GetTime();
#if WILL_EDITOR
        engineContext->frameStatus.bAssetGenerationPending = assetGenerator->GetTotalTextureGenerateCount() + assetGenerator->GetTotalModelGenerateCount() > 0;
        if (!bGenPipelineWakeSent && renderThread->GetPipelineManager()->IsCategoryReady(Render::PipelineCategory::AssetGeneration)) {
            assetGenerator->Wake();
            bGenPipelineWakeSent = true;
        }
        mcpServer->Drain(engineContext, engineState);
#endif

        //
        {
            ZoneScopedN("GameFrame");
            const Engine::InputFrame& currentInput = inputManager->GetCurrentInput();
            PollCapture(engineState->input, currentInput);
            ResolveInputActions(currentInput, engineState->inputContext, engineState->input);
            if (engineState->input.bBindingsDirty) {
                SaveInputConfig(engineState->input, engineState->projectConfig, engineState->allocator);
                engineState->input.bBindingsDirty = false;
            }
            systemGraph.BeginFrame(); {
                ZoneScopedN("PreUpdate");
                systemGraph.BeginPhase(SystemPhase::PreUpdate, CurrentSystemConditions(engineState));
                CollectPreUpdate(engineContext, engineState, systemGraph);
                systemGraph.ExecutePhase(engineContext, engineState);
            } {
                ZoneScopedN("GameUpdate");
                systemGraph.BeginPhase(SystemPhase::GameUpdate, CurrentSystemConditions(engineState));
                gameFunctions.gameCollect(engineContext, engineState, systemGraph);
                systemGraph.ExecutePhase(engineContext, engineState);
            } {
                ZoneScopedN("PostUpdate");
                systemGraph.BeginPhase(SystemPhase::PostUpdate, CurrentSystemConditions(engineState));
                CollectPostUpdate(engineContext, engineState, systemGraph);
                systemGraph.ExecutePhase(engineContext, engineState);
            }

            inputManager->FrameReset();

            Core::TimeFrame& rt = engineState->renderTimeFrame;
            const Core::TimeFrame& ct = *engineState->timeFrame;
            rt.deltaTime += ct.deltaTime;
            rt.totalTime = ct.totalTime;
            rt.frameCount = ct.frameCount;
            rt.gameFps = ct.gameFps;
            rt.renderDeltaTime = ct.renderDeltaTime;
            rt.renderTotalTime = ct.renderTotalTime;
            rt.renderFps = ct.renderFps;
        }


        //
        {
            ZoneScopedN("PrepareRenderFrameData");
            // Catches a render frame that finished while this game frame was already running after a physics-deadline wake.
            if (!bHaveRenderSlot && !bCatchUpTick && !bCarriedRenderSlot) { bHaveRenderSlot = engineRenderSynchronization->gameFrames.TryAcquire(); }
            if (bHaveRenderSlot) {
                //
                {
                    ZoneScopedN("UpdateRender");
                    timeManager->UpdateRender();
                }

                Render::FrameBuffer* frameBufferFramesInFlightAgo = engineRenderSynchronization->GetFrameBufferMinusFIF();
                engineContext->lastKnownStableIdUnderCursor = frameBufferFramesInFlightAgo->stableIdUnderCursor;

                if (renderThread->IsProbeCaptureReady() && !engineContext->probeCapture.bReady.load(std::memory_order_acquire)) {
                    const uint32_t captureSquare = renderThread->GetProbeCaptureSize();
                    const uint16_t* capturePixels = renderThread->GetProbeCapturePixels();
                    if (captureSquare > 0 && capturePixels != nullptr) {
                        const size_t halfCount = static_cast<size_t>(captureSquare) * captureSquare * 4;
                        engineContext->probeCapture.pixels = Core::HeapArray<uint16_t>(&memoryManager.AssetsScratch(), Core::AllocTag::EngineContext, halfCount);
                        memcpy(engineContext->probeCapture.pixels.Data(), capturePixels, halfCount * sizeof(uint16_t));
                        engineContext->probeCapture.captureSize = captureSquare;
                        engineContext->probeCapture.preExposure = renderThread->GetProbeCapturePreExposure();
                        engineContext->probeCapture.bReady.store(true, std::memory_order_release);
                    }
                    renderThread->ReleaseProbeCapture();
                }

                if (renderThread->IsShadowBakeReady() && !engineContext->shadowBakeCapture.bReady.load(std::memory_order_acquire)) {
                    const uint32_t resolution = renderThread->GetShadowBakeResolution();
                    const size_t texelCount = static_cast<size_t>(resolution) * resolution;
                    engineContext->shadowBakeCapture.pixels = Core::HeapArray<uint16_t>(&memoryManager.AssetsScratch(), Core::AllocTag::EngineContext, texelCount);
                    memcpy(engineContext->shadowBakeCapture.pixels.Data(), renderThread->GetShadowBakePixels(), texelCount * sizeof(uint16_t));
                    engineContext->shadowBakeCapture.resolution = resolution;
                    engineContext->shadowBakeCapture.requestId = renderThread->GetShadowBakeRequestId();
                    engineContext->shadowBakeCapture.bReady.store(true, std::memory_order_release);
                    renderThread->ReleaseShadowBake();
                }

                const Render::RadianceCacheStatistics wcStats = renderThread->GetRendererStatistics().radianceCache;
                engineContext->radianceCacheStats = {wcStats.occupiedSlots, wcStats.cellsCarried, wcStats.cellsEvicted, wcStats.insertsFailed, wcStats.cellsShaded};
                const Render::ReGIRStatistics regirStats = renderThread->GetRendererStatistics().regir;
                engineContext->regirStats.activeCells = regirStats.activeCells;
                engineContext->regirStats.insertsFailed = regirStats.insertsFailed;
                engineContext->regirStats.gatherOverflow = regirStats.gatherOverflow;
                engineContext->regirStats.coneRejected = regirStats.coneRejected;
                static_assert(sizeof(Engine::ReGIRCursorCell) == sizeof(Render::ReGIRCursorCell));
                std::memcpy(&engineContext->regirStats.cursor, &regirStats.cursor, sizeof(Engine::ReGIRCursorCell));
                const Render::WorldGridCursorCell worldGridCursor = renderThread->GetRendererStatistics().worldGrid.cursor;
                static_assert(sizeof(Engine::WorldGridCursorCell) == sizeof(Render::WorldGridCursorCell));
                std::memcpy(&engineContext->worldGridCursor, &worldGridCursor, sizeof(Engine::WorldGridCursorCell));

                Engine::PickPixelState& pick = engineState->debug.pick;
                if (pick.bPending) {
                    const Render::PickPixelResult pickResult = renderThread->GetRendererStatistics().pick;
                    if (pickResult.requestId == pick.requestId) {
                        pick.resolvedRequestId = pickResult.requestId;
                        pick.bHit = pickResult.valid != 0u;
                        pick.instanceIndex = pickResult.instanceIndex;
                        pick.meshletIndex = pickResult.meshletIndex;
                        pick.triangleIndex = pickResult.triangleIndex;
                        pick.viewDepth = pickResult.viewDepth;
                        pick.worldPos = glm::vec3(pickResult.worldPos[0], pickResult.worldPos[1], pickResult.worldPos[2]);
                        pick.bPending = false;
                    }
                }

                Render::FrameBuffer* currentFrameBuffer = engineRenderSynchronization->GetCurrentFrameBuffer();
                ImDrawDataSnapshot* currentImguiSnapshot = engineRenderSynchronization->GetCurrentImguiSnapshot();
                currentFrameBuffer->currentFrameBuffer = engineRenderSynchronization->currentRenderFrame;
                currentFrameBuffer->bLogRDG = bLogRDG || engineState->requests.bLogRDG;
                engineState->requests.bLogRDG = false;
                currentFrameBuffer->bDrawImgui = bDrawImgui || engineContext->bDrawGameImgui;

                engineRenderSynchronization->renderFrameBuffer[engineRenderSynchronization->currentRenderFrame] = engineRenderSynchronization->currentFrameBufferIndex;

                //
                {
                    ZoneScopedN("SwapchainRecreate");
                    engineRenderSynchronization->GetCurrentFrameBuffer()->swapchainRecreateCommand.bIsMinimized = bMinimized;
                    if (bRequireSwapchainRecreate) {
                        engineRenderSynchronization->GetCurrentFrameBuffer()->swapchainRecreateCommand.bEngineCommandsRecreate = true;

                        int32_t w;
                        int32_t h;
                        SDL_GetWindowSize(window, &w, &h);
                        engineRenderSynchronization->GetCurrentFrameBuffer()->swapchainRecreateCommand.windowWidth = w;
                        engineRenderSynchronization->GetCurrentFrameBuffer()->swapchainRecreateCommand.windowHeight = h;
                        bRequireSwapchainRecreate = false;
                    }
                    else {
                        engineRenderSynchronization->GetCurrentFrameBuffer()->swapchainRecreateCommand.bEngineCommandsRecreate = false;
                    }
                }

                //
                {
                    ZoneScopedN("ImGui");
                    ImGui_ImplVulkan_NewFrame();
                    ImGui_ImplSDL3_NewFrame();
                    const ImGuiMouseCursor imguiCursor = ImGui::GetMouseCursor();
                    const int32_t cursor = ImGui::GetIO().MouseDrawCursor || imguiCursor == ImGuiMouseCursor_None ? -1 : imguiCursor;
                    if (windowRequests.cursor.exchange(cursor, std::memory_order_relaxed) != cursor) { RequestWindowUpdate(); } {
                        std::lock_guard lock(engineRenderSynchronization->imguiTextureQueueMutex);
                        engineRenderSynchronization->imguiTextureQueue.PreNewFrame();
                    }
                    ImGui::NewFrame();

                    EditorImgui();
                }

                // Viewport
                {
                    constexpr auto VIEWPORT_SETTLE_TIME = std::chrono::milliseconds(100);
                    const WindowContext& wc = engineContext->windowContext;
                    Render::FrameBuffer* frameBuffer = engineRenderSynchronization->GetCurrentFrameBuffer();
                    frameBuffer->presentRect = {wc.viewportOffsetX, wc.viewportOffsetY, wc.viewportWidth, wc.viewportHeight};

                    const auto now = std::chrono::steady_clock::now();
                    if (bViewportChanged) {
                        viewportChangedTime = now;
                        bViewportChanged = false;
                    }
                    const bool bOutputStale = wc.viewportWidth != sentViewportWidth || wc.viewportHeight != sentViewportHeight;
                    if (bOutputStale && now - viewportChangedTime >= VIEWPORT_SETTLE_TIME) {
                        frameBuffer->viewportResizeCommand = {true, wc.viewportWidth, wc.viewportHeight};
                        sentViewportWidth = wc.viewportWidth;
                        sentViewportHeight = wc.viewportHeight;
                    }
                    else {
                        frameBuffer->viewportResizeCommand.bEngineCommandsResize = false;
                    }
                }


                const Vec2 currentMousePositionAbsolute = inputManager->GetCurrentInput().mousePositionAbsolute;
                glm::uvec2 mousePos = {
                    currentMousePositionAbsolute.x - engineContext->windowContext.viewportOffsetX,
                    currentMousePositionAbsolute.y - engineContext->windowContext.viewportOffsetY
                };
                mousePos.y = engineContext->windowContext.viewportHeight - 1 - mousePos.y;
                engineRenderSynchronization->GetCurrentFrameBuffer()->currentMousePosition = {(mousePos.x), (mousePos.y)};
                //
                {
                    ZoneScopedN("PrepareFrame");
                    engineState->timeFrame = &engineState->renderTimeFrame;
                    Render::FrameBuffer* frameBuffer = engineRenderSynchronization->GetCurrentFrameBuffer();
                    engineContext->services.frameBuffer = frameBuffer;
                    systemGraph.BeginPhase(SystemPhase::PrepareFrame, CurrentSystemConditions(engineState));
                    CollectPrepareFrame(engineContext, engineState, systemGraph);
                    systemGraph.ExecutePhase(engineContext, engineState);
                    gameFunctions.gamePrepareFrame(engineContext, engineState);
                    ScrubFrame(engineContext, engineState);
                    engineContext->services.frameBuffer = nullptr;

                    Engine::FrameCadenceState& cadence = engineState->debug.cadence;
                    Engine::FrameCadenceSample& sample = cadence.samples[cadence.next];
                    const Render::ViewData& viewData = MainViewFamily(*frameBuffer).mainView.currentViewData;
                    sample.tickStartUs = tickStartUs;
                    sample.handoffUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    sample.renderFrame = engineContext->currentRenderFrame;
                    sample.contentDtMs = engineState->renderTimeFrame.deltaTime * 1000.0f;
                    sample.gameWaitMs = gameWaitMs;
                    const uint64_t frameCount = engineState->renderTimeFrame.frameCount;
                    sample.ticks = frameCount > cadence.lastFrameCount ? static_cast<uint32_t>(frameCount - cadence.lastFrameCount) : 0u;
                    sample.cameraPos = viewData.cameraPos;
                    sample.cameraForward = viewData.cameraForward;
                    cadence.lastFrameCount = std::max(cadence.lastFrameCount, frameCount);
                    cadence.next = (cadence.next + 1) % Engine::FrameCadenceState::CAPACITY;
                    cadence.count = std::min(cadence.count + 1, Engine::FrameCadenceState::CAPACITY);

                    engineState->renderTimeFrame = {};
                }

                //
                {
                    ZoneScopedN("SwapAndPrepare");
                    Core::TimeFrame& handoffTimeFrame = engineRenderSynchronization->GetCurrentFrameBuffer()->timeFrame;
                    handoffTimeFrame = timeManager->GetTime();
                    engineRenderSynchronization->GetCurrentFrameBuffer()->renderFrame = engineContext->currentRenderFrame;
                    const Render::RendererStatistics renderStats = renderThread->GetRendererStatistics();
                    handoffTimeFrame.renderWallMs = renderStats.wallFrameMs;
                    handoffTimeFrame.renderWorkMs = renderStats.workFrameMs;
                    handoffTimeFrame.gpuFrameMs = renderStats.gpuSpanMs;
                    handoffTimeFrame.gpuWaitMs = renderStats.gpuWaitMs;
                    handoffTimeFrame.presentWaitMs = renderStats.presentWaitMs;

                    const auto handoffTime = std::chrono::steady_clock::now();
                    const float sinceHandoffMs = std::chrono::duration<float, std::milli>(handoffTime - lastHandoffTime).count();
                    if (sinceHandoffMs < 1000.0f) {
                        const float gameWorkMs = std::max(sinceHandoffMs - gameWaitMs, 0.0f);
                        smoothedGameWorkMs = smoothedGameWorkMs <= 0.0f ? gameWorkMs : smoothedGameWorkMs + (gameWorkMs - smoothedGameWorkMs) * 0.02f;
                    }
                    lastHandoffTime = handoffTime;
                    gameWaitMs = 0.0f;
                    handoffTimeFrame.gameWorkMs = smoothedGameWorkMs;
                    engineContext->frameStatus.gameWorkMs = smoothedGameWorkMs;
                    PrepareImgui(currentImguiSnapshot);
                }

                engineContext->currentRenderFrame++;
                engineRenderSynchronization->NextFrameBuffer();
                engineRenderSynchronization->NextRenderFrame();
                // Clear the frame buffer to be accumulated until the next render frame
                engineRenderSynchronization->GetCurrentFrameBuffer()->Reinitialize();

                engineRenderSynchronization->renderFrames.Release();
            }
        }

        gameFunctions.gameEndFrame(engineContext, engineState);
        EndFrame(engineContext);
    }

    scheduler->DeRegisterExternalTaskThread();
    SDL_Event exitEvent{};
    exitEvent.type = engineThreadExitEvent;
    SDL_PushEvent(&exitEvent);
}

void WillEngine::PrepareImgui(ImDrawDataSnapshot* imguiSnapshot)
{
    ZoneScopedN("PreparingImGui")
    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData(); {
        std::lock_guard lock(engineRenderSynchronization->imguiTextureQueueMutex);
        engineRenderSynchronization->imguiTextureQueue.QueueRequests(drawData);
    }
    imguiSnapshot->SnapUsingSwap(drawData, ImGui::GetTime());
}

void WillEngine::Cleanup()
{
    ZoneScopedN("Cleanup");
#if WILL_EDITOR
    if (mcpServer) {
        ZoneScopedN("MCPServerShutdown");
        mcpServer->RequestShutdown();
        mcpServer->Join();
        mcpServer->~MCPServer();
        memoryManager.PersistentFree(mcpServer);
        mcpServer = nullptr;
    }
#endif

#if WILL_EDITOR
    {
        ZoneScopedN("AssetGeneratorJoin");
        assetGenerator->Join();
    }
#endif
    {
        ZoneScopedN("AsyncAssetLoadJoin");
        asyncAssetLoadManager->Join();
    } {
        ZoneScopedN("SchedulerWaitAll");
        scheduler->WaitforAll();
    } {
        ZoneScopedN("GPUDispatcherShutdown");
        gpuDispatcher->Shutdown();
    } {
        ZoneScopedN("RenderThreadShutdown");
        renderThread->RequestShutdown();
        renderThread->Join();
    } {
        ZoneScopedN("GameShutdown");
        gameFunctions.gameUnload(engineContext, engineState);
        gameFunctions.gameShutdown(engineContext, engineState);
        if (engineContext->gameState) {
            memoryManager.PersistentFree(engineContext->gameState);
            engineContext->gameState = nullptr;
        }
    } {
        ZoneScopedN("RegistryTeardown");
        Engine::SystemRegistry registry{engineState->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Lifecycle/RegistryTeardown"};
        registry.ClearAll();
        PlaybackCommands(engineContext, engineState, registry);
        engineState->~EngineState();
    } {
        ZoneScopedN("SchedulerShutdown");
        scheduler->ShutdownNow();
    }
    engineContext->scheduler = nullptr; {
        ZoneScopedN("EngineContextDestroy");
        engineContext->~EngineContext();
    } {
        ZoneScopedN("InputManagerDestroy");
        inputManager->~InputManager();
    }

#if WILL_EDITOR
    {
        ZoneScopedN("AssetGeneratorDestroy");
        assetGenerator->~AssetGenerator();
    }
#endif

    {
        ZoneScopedN("PhysicsWorldDestroy");
        physicsWorld->~PhysicsWorld();
    } {
        ZoneScopedN("MaterialManagerDestroy");
        materialManager->~MaterialManager();
    } {
        ZoneScopedN("AssetManagerDestroy");
        assetManager->~AssetManager();
    } {
        ZoneScopedN("AsyncAssetLoadDestroy");
        asyncAssetLoadManager->~AsyncAssetLoadManager();
    } {
        ZoneScopedN("GPUDispatcherDestroy");
        gpuDispatcher->~GPUDispatcher();
    } {
        ZoneScopedN("AudioManagerDestroy");
        audioManager->~AudioManager();
    } {
        ZoneScopedN("RenderThreadDestroy");
        renderThread->~RenderThread();
    } {
        ZoneScopedN("FrameSyncDestroy");
        engineRenderSynchronization->~FrameSync();
    } {
        ZoneScopedN("TaskSchedulerDestroy");
        scheduler->~TaskScheduler();
    } {
        ZoneScopedN("WindowDestroy");
        for (SDL_Cursor*& cursor : systemCursors) {
            SDL_DestroyCursor(cursor);
            cursor = nullptr;
        }
        std::destroy_at(windowEvents);
        windowEvents = nullptr;
        SDL_DestroyWindow(window);
    }
    window = nullptr;
    gMemory = nullptr;

#ifndef GAME_STATIC
    {
        ZoneScopedN("GameDllUnload");
        gameDll.Unload();
    }
#endif

#if LOGGING_ENABLED
    {
        ZoneScopedN("LoggerShutdown");
        engineLogger->Shutdown();
        engineLogger->~CategoryLogger();
    }
#endif
}
}
