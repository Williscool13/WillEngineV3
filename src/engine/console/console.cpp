//
// Created by William on 2026-07-15.
//

#include "console.h"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>

#include "engine/engine_api.h"
#include "engine/frame_pacing.h"
#include "engine/include/engine_context.h"
#include "utils/logging/log.h"
#include "utils/logging/category_logger.h"
#include "engine/components/camera_components.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/render_components.h"
#include "engine/components/render/light_components.h"
#include "engine/components/render/reflection_probe_component.h"
#include "engine/material_manager.h"
#include "render/shaders/lights_interop.h"
#include "render/gpu_failure.h"
#include "engine/input/engine_actions.h"
#include "engine/systems/camera_system.h"
#include "engine/systems/runtime_save.h"
#include "engine/systems/scene_system.h"
#include "engine/systems/system_graph.h"
#include "engine/ui/ui_zindex.h"
#include "physics/physics_world.h"
#include "core/containers/inline_vector.h"
#include "engine/asset_loader.h"

namespace Engine::Console
{
constexpr size_t HELP_LIST_LIMIT = 40;

static StringID CommandId(const char* name)
{
    return StringID(Hash(name, strlen(name)));
}

static Clay_Color LevelColor(spdlog::level::level_enum level)
{
    switch (level) {
        case spdlog::level::trace: return {140, 140, 140, 255};
        case spdlog::level::debug: return {160, 170, 210, 255};
        case spdlog::level::warn: return {230, 200, 90, 255};
        case spdlog::level::err: return {235, 95, 95, 255};
        case spdlog::level::critical: return {255, 60, 60, 255};
        default: return {220, 220, 220, 255};
    }
}

static void PushHistory(ConsoleState& c, const char* line)
{
    if (!c.history.IsEmpty() && c.history.Back() == line) {
        return;
    }
    if (c.history.IsFull()) {
        c.history.RemoveAt(0);
    }
    c.history.PushBack(Core::InlineString<256>(line));
}

bool ExecuteCommand(Engine::EngineContext* ctx, Engine::EngineState* state, const char* line)
{
    Core::InlineString<256> echo("] ");
    echo.Append(line);
    Print(state, echo.c_str());

    Core::InlineString<256> work(line);
    Core::InlineVector<const char*, 32> args;
    char* p = work.buf;
    while (*p != '\0' && args.Size() < args.GetCapacity()) {
        while (*p == ' ' || *p == '\t') { ++p; }
        if (*p == '\0') {
            break;
        }
        args.PushBack(p);
        while (*p != '\0' && *p != ' ' && *p != '\t') { ++p; }
        if (*p != '\0') {
            *p = '\0';
            ++p;
        }
    }

    if (args.IsEmpty()) {
        return false;
    }

    ConsoleState& c = state->console;
    if (const size_t* index = c.commandMapping.Find(CommandId(args[0]))) {
        c.commands[*index].callback(ctx, state, Core::Span<const char*>(args.Data(), args.Size()));
        return true;
    }

    Core::InlineString<256> err("Unknown command: ");
    err.Append(args[0]);
    Print(state, err.c_str());
    return false;
}

void Print(Engine::EngineState* state, const char* text)
{
    LOG_INFO(Engine, "[console] {}", text);
    ConsoleState& c = state->console;
    if (c.lines.IsFull()) {
        c.lines.RemoveAt(0);
    }
    c.lines.PushBack(Core::InlineString<256>(text));
    c.totalPrinted++;
    c.bScrollToBottom = true;
}

void Register(Engine::EngineState* state, Origin origin, const char* name, const char* help, CommandCallback callback)
{
    ConsoleState& c = state->console;
    const StringID id = CommandId(name);
    if (const size_t* existing = c.commandMapping.Find(id)) {
        Command& cmd = c.commands[*existing];
        assert(cmd.name == name && "console command StringID collision between two differently named commands");
        cmd.help = Core::InlineString<128>(help);
        cmd.callback = std::move(callback);
        cmd.origin = origin;
        return;
    }
    if (c.commands.IsFull()) {
        LOG_ERROR(Engine, "Console command '{}' dropped, MAX_COMMANDS ({}) reached", name, MAX_COMMANDS);
        assert(false && "console command overflow");
        return;
    }
    Command cmd;
    cmd.name = Core::ShortString(name);
    cmd.help = Core::InlineString<128>(help);
    cmd.callback = std::move(callback);
    cmd.origin = origin;
    c.commandMapping.Insert(id, c.commands.Size());
    c.commands.PushBack(std::move(cmd));
}

size_t GetCommandCount(const Engine::EngineState* state)
{
    return state->console.commands.Size();
}

CommandInfo GetCommandInfo(const Engine::EngineState* state, const size_t index)
{
    const Command& cmd = state->console.commands[index];
    return {cmd.name.c_str(), cmd.help.c_str()};
}

void ClearGameCommands(Engine::EngineState* state)
{
    ConsoleState& c = state->console;
    for (size_t i = c.commands.Size(); i-- > 0;) {
        if (c.commands[i].origin == Origin::Game) {
            c.commands.RemoveAt(i);
        }
    }
    c.commandMapping.Clear();
    for (size_t i = 0; i < c.commands.Size(); ++i) {
        c.commandMapping.Insert(CommandId(c.commands[i].name.c_str()), i);
    }
}

static void VerifyLights(Engine::EngineState* state, Engine::SystemRegistry& registry);

void RegisterBuiltinCommands(Engine::EngineState* state)
{
    Register(state, Origin::Engine, "help", "List commands; `help <prefix>` narrows the list", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        const ConsoleState& c = state->console;
        const char* prefix = args.Size() > 1 ? args[1] : "";
        const size_t prefixLen = strlen(prefix);
        if (prefixLen == 0 && c.commands.Size() > HELP_LIST_LIMIT) {
            Print(state, Core::InlineString<256>::Format("  %zu commands registered; use `help <prefix>` to list a subset", c.commands.Size()).c_str());
            return;
        }
        for (auto& cmd : c.commands) {
            if (strncmp(cmd.name.c_str(), prefix, prefixLen) != 0) { continue; }
            Core::InlineString<256> l("  ");
            l.Append(cmd.name);
            l.Append(" - ");
            l.Append(cmd.help);
            Print(state, l.c_str());
        }
    });

    Register(state, Origin::Engine, "clear", "Clear the console output", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->console.lines.Clear();
    });

    Register(state, Origin::Engine, "echo", "Print the arguments back", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        Core::InlineString<256> l;
        for (size_t i = 1; i < args.Size(); ++i) {
            if (i > 1) {
                l.Append(" ");
            }
            l.Append(args[i]);
        }
        Print(state, l.c_str());
    });

    Register(state, Origin::Engine, "r.reset", "Full renderer cache clear", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->requests.RequestRenderReset(Render::RenderReset::Flush);
    });

    Register(state, Origin::Engine, "r.lights.verify", "Checks every analytic light slot against its component (stale), and lists non-zero slots no entity owns (orphan)", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/r.lights.verify"};
        VerifyLights(state, registry);
    });

    Register(state, Origin::Engine, "r.gtao", "`r.gtao 0|1` toggles ambient occlusion", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            state->lighting.gtaoConfig.bEnabled = args[1][0] != '0';
        }
        Print(state, state->lighting.gtaoConfig.bEnabled ? "  gtao on" : "  gtao off");
    });

    Register(state, Origin::Engine, "r.cull_freeze", "`r.cull_freeze 0|1` freezes culling at the current camera (the Freeze checkbox); fly out to see what it kept", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            state->debug.render.bOcclusionFreeze = args[1][0] != '0';
        }
        Print(state, state->debug.render.bOcclusionFreeze ? "  cull freeze on" : "  cull freeze off");
    });

    Register(state, Origin::Engine, "r.gi_deconstruct", "`r.gi_deconstruct <0-7>` GI deconstruct mode (1 cache cell id, 2 cache radiance, 3 ddgi cheb, 4 ddgi margin, 5 ddgi coverage, 6 ddgi irradiance, 7 volume coverage, 8 ddgi cascade); pair with `r.view gi_deconstruct_target`",
             [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
                 if (args.Size() > 1) {
                     state->debug.render.giDeconstructMode = std::clamp(static_cast<int32_t>(std::strtol(args[1], nullptr, 10)), 0, 8);
                 }
                 Print(state, Core::InlineString<64>::Format("  gi_deconstruct %d", state->debug.render.giDeconstructMode).c_str());
             });

    Register(state, Origin::Engine, "r.diag", "`r.diag <zone> 0|1` shows a Diagnostics window readout (radiance_cache, regir, regir_cursor, world_grid_cursor, emissive, stores); no args lists every zone",
             [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
                 struct DiagZone
                 {
                     const char* name;
                     bool* flag;
                 };
                 Engine::DiagnosticsState& diagnostics = state->debug.diagnostics;
                 const DiagZone zones[] = {
                     {"radiance_cache", &diagnostics.bRadianceCache},
                     {"regir", &diagnostics.bReGIR},
                     {"regir_cursor", &diagnostics.bReGIRCursor},
                     {"world_grid_cursor", &diagnostics.bWorldGridCursor},
                     {"emissive", &diagnostics.bEmissive},
                     {"stores", &diagnostics.bStores},
                     {"physics", &diagnostics.bPhysics},
                 };
                 if (args.Size() <= 1) {
                     for (const DiagZone& zone : zones) {
                         Print(state, Core::InlineString<64>::Format("  %s %s", zone.name, *zone.flag ? "on" : "off").c_str());
                     }
                     return;
                 }
                 for (const DiagZone& zone : zones) {
                     if (strcmp(args[1], zone.name) != 0) { continue; }
                     if (args.Size() > 2) {
                         *zone.flag = args[2][0] != '0';
                     }
                     Print(state, Core::InlineString<64>::Format("  %s %s", zone.name, *zone.flag ? "on" : "off").c_str());
                     return;
                 }
                 Print(state, "  usage: r.diag <radiance_cache|regir|regir_cursor|world_grid_cursor|emissive|stores> 0|1");
             });

    Register(state, Origin::Engine, "r.groundtruth", "`r.groundtruth off|di|gi|full [spp]` switches the path-traced reference and restarts its accumulation", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        static constexpr const char* MODE_NAMES[] = {"off", "di", "gi", "full"};
        Engine::LightingState& lighting = state->lighting;
        if (args.Size() > 1) {
            bool bMatched = false;
            for (uint32_t i = 0; i < 4; ++i) {
                if (strcmp(args[1], MODE_NAMES[i]) != 0) { continue; }
                lighting.groundTruthMode = static_cast<Render::GroundTruthMode>(i);
                bMatched = true;
            }
            if (!bMatched) {
                Print(state, "  usage: r.groundtruth off|di|gi|full [spp]");
                return;
            }
            if (args.Size() > 2) {
                lighting.groundTruthSpp = std::clamp(static_cast<int32_t>(std::strtol(args[2], nullptr, 10)), 1, 32);
            }
            lighting.bResetGroundTruth = true;
        }
        Print(state, Core::InlineString<64>::Format("  groundtruth %s, %d spp", MODE_NAMES[static_cast<uint32_t>(lighting.groundTruthMode)], lighting.groundTruthSpp).c_str());
    });

    Register(state, Origin::Engine, "w.cam", "`w.cam <1-9>` jumps the editor camera to a saved bookmark (shift-click a Cam slot to save)", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        const int32_t slot = args.Size() > 1 ? static_cast<int32_t>(std::strtol(args[1], nullptr, 10)) - 1 : -1;
        if (slot < 0 || slot >= Engine::MAX_CAMERA_PRESETS) {
            Print(state, "  usage: w.cam <1-9>");
            return;
        }
        const Engine::CameraPreset& preset = state->projectConfig.cameraPresets[slot];
        if (!preset.bSet) {
            Print(state, Core::InlineString<64>::Format("  cam %d is empty", slot + 1).c_str());
            return;
        }
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.cam"};
        auto camView = registry.View<Engine::Mut<Component::TransformComponent>, Component::CameraRuntime, Component::EditorCameraTag>();
        const entt::entity camEntity = camView.front();
        if (camEntity == entt::null) {
            Print(state, "  no editor camera");
            return;
        }
#if !WILL_EDITOR
        Engine::EnableDebugCamera(state, registry);
#endif
        auto& transform = camView.get<Component::TransformComponent>(camEntity);
        transform.translation = preset.translation;
        transform.rotation = preset.rotation;
        state->requests.RequestRenderReset(Render::RenderReset::Cut);
        Print(state, Core::InlineString<64>::Format("  cam %d", slot + 1).c_str());
    });

    Register(state, Origin::Engine, "w.debug_camera", "`w.debug_camera 0|1` renders the editor camera in place of the game camera, starting from the game camera's pose; w.cam and MCP set_camera turn it on outside the editor", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            if (args[1][0] != '0') {
                Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.debug_camera"};
                Engine::EnableDebugCamera(state, registry);
            }
            else {
                state->debug.bDebugCamera = false;
            }
            state->requests.RequestRenderReset(Render::RenderReset::Cut);
        }
        Print(state, state->debug.bDebugCamera ? "  debug camera on" : "  debug camera off");
    });

#ifdef WDEBUG
    Register(state, Origin::Engine, "w.gpu_fault", "`w.gpu_fault acquire|present|present_wait|stall|lost` fakes a GPU failure; the first three rebuild the swapchain, stall and lost write recovery scenes and exit", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        constexpr struct { const char* name; Render::DebugGpuFault fault; } FAULTS[] = {
            {"acquire", Render::DebugGpuFault::Acquire},
            {"present", Render::DebugGpuFault::Present},
            {"present_wait", Render::DebugGpuFault::PresentWait},
            {"stall", Render::DebugGpuFault::Stall},
            {"lost", Render::DebugGpuFault::DeviceLost},
        };
        for (const auto& entry : FAULTS) {
            if (args.Size() > 1 && std::strcmp(args[1], entry.name) == 0) {
                Render::RequestDebugGpuFault(entry.fault);
                Print(state, "  fault requested");
                return;
            }
        }
        Print(state, "  usage: w.gpu_fault acquire|present|present_wait|stall|lost");
    });
#endif

    Register(state, Origin::Engine, "w.scene","`w.scene <1-9>` unloads everything and loads a saved scene slot (shift-click a scene slot to bind)", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        const int32_t slot = args.Size() > 1 ? static_cast<int32_t>(std::strtol(args[1], nullptr, 10)) - 1 : -1;
        if (slot < 0 || slot >= Engine::MAX_SCENE_SLOTS) {
            Print(state, "  usage: w.scene <1-9>");
            return;
        }
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.scene"};
        if (!LoadSceneSlot(ctx, state, registry, slot)) {
            Print(state, Core::InlineString<64>::Format("  scene %d is empty or unregistered", slot + 1).c_str());
            return;
        }
        Print(state, Core::InlineString<192>::Format("  scene %d '%s'", slot + 1, state->scene.currentSceneName.c_str()).c_str());
    });

    Register(state, Origin::Engine, "w.runtime.save", "Writes the current scene's runtime state to <scene>.wruntimescene (play or simulate)", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.runtime.save"};
        Print(state, SaveRuntimeScene(ctx, state, registry, state->scene.currentSceneId) ? "  saved runtime scene" : "  save failed, see the log");
    });

#if LOGGING_ENABLED
    Register(state, Origin::Engine, "w.log_level", "`w.log_level <trace|debug|info|warn|error|critical|off> [category]` sets the runtime log level of one category (Engine, Renderer, Asset, ...) or all of them",
             [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
                 if (args.Size() < 2) {
                     Print(state, "  usage: w.log_level <trace|debug|info|warn|error|critical|off> [category]");
                     return;
                 }
                 const char* category = args.Size() > 2 ? args[2] : nullptr;
                 if (!Utils::CategoryLogger::SetLevel(args[1], category)) {
                     Print(state, "  unknown level or category");
                     return;
                 }
                 Print(state, Core::InlineString<128>::Format("  %s set to %s", category ? category : "all loggers", args[1]).c_str());
             });
#endif

    Register(state, Origin::Engine, "w.rescan", "Rescan assets, materials and scenes", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        ctx->rescan.bResources = true;
        ctx->rescan.bMaterials.store(true, std::memory_order_release);
        Print(state, "  rescan queued");
    });

    Register(state, Origin::Engine, "w.skinned_model", "`w.skinned_model <load|unload|info> <name>` takes or drops a ref on a skinned model, or prints its load state", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() < 3) {
            Print(state, "  usage: w.skinned_model <load|unload|info> <name>");
            return;
        }
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.skinned_model"};
        IAssetLoader& assets = registry.Assets();
        const Assets::SkinnedModelID id = assets.FindSkinnedModelByName(args[2]);
        if (!id.IsValid()) {
            Print(state, "  no skinned model with that name");
            return;
        }
        if (strcmp(args[1], "load") == 0) {
            if (state->console.skinnedModelRefs.IsFull()) {
                Print(state, "  too many refs held");
                return;
            }
            const Assets::SkinnedModelHandle handle = assets.LoadSkinnedModel(id);
            if (!handle.IsValid()) {
                Print(state, "  load failed");
                return;
            }
            state->console.skinnedModelRefs.PushBack(handle);
            Print(state, Core::InlineString<64>::Format("  refs held: %zu", state->console.skinnedModelRefs.Size()).c_str());
            return;
        }

        size_t refIndex = state->console.skinnedModelRefs.Size();
        for (size_t i = 0; i < state->console.skinnedModelRefs.Size(); ++i) {
            const Assets::SkinnedModel* model = assets.GetSkinnedModel(state->console.skinnedModelRefs[i]);
            if (model && model->modelId == id) { refIndex = i; }
        }
        if (refIndex == state->console.skinnedModelRefs.Size()) {
            Print(state, "  no ref held on that model; `w.skinned_model load` it first");
            return;
        }
        const Assets::SkinnedModelHandle handle = state->console.skinnedModelRefs[refIndex];
        if (strcmp(args[1], "unload") == 0) {
            assets.UnloadSkinnedModel(handle);
            state->console.skinnedModelRefs.RemoveAt(refIndex);
            Print(state, Core::InlineString<64>::Format("  refs held: %zu", state->console.skinnedModelRefs.Size()).c_str());
            return;
        }

        const Assets::SkinnedModel* model = assets.GetSkinnedModel(handle);
        const char* loadState = model->modelLoadState == Assets::SkinnedModel::ModelLoadState::Loaded ? "loaded"
                              : model->modelLoadState == Assets::SkinnedModel::ModelLoadState::FailedToLoad ? "failed" : "loading";
        const Assets::StaticModelData& data = model->modelData;
        const Assets::SkinData& skin = model->skin;
        Print(state, Core::InlineString<256>::Format("  %s: %s, vertex offset %u, index offset %u, skin offset %u, %u influences, primitives %zu, joints %zu, clips %zu, channels %zu, keys %zu",
                                                     model->name.c_str(), loadState, data.vertexPositionAllocation.offset, data.indexAllocation.offset, skin.skinAllocation.offset, skin.influences,
                                                     skin.primitiveRanges.Size(), skin.joints.Size(), skin.clips.Size(), skin.channels.Size(), skin.keyTimes.Size()).c_str());
        for (size_t c = 0; c < skin.clips.Size(); ++c) {
            Print(state, Core::InlineString<128>::Format("    clip %zu '%s' %.3f s, %u channels", c, skin.clips[c].name, skin.clips[c].duration, skin.clips[c].channelCount).c_str());
        }
        for (size_t p = 0; p < data.lodIndices.Size() && p < skin.primitiveRanges.Size(); ++p) {
            Print(state, Core::InlineString<128>::Format("    primitive %zu: vertices %u + %u, lod0 indices at %u, %u triangles", p, skin.primitiveRanges[p].vertexOffset,
                                                         skin.primitiveRanges[p].vertexCount, data.lodIndices[p].indexOffset[0], data.lodIndices[p].triangleCount[0]).c_str());
        }
    });

    Register(state, Origin::Engine, "w.toast", "`w.toast <info|warn|error> <text>` shows a toast", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() < 3) {
            Print(state, "  usage: w.toast <info|warn|error> <text>");
            return;
        }
        const ToastLevel level = strcmp(args[1], "error") == 0 ? ToastLevel::Error : strcmp(args[1], "warn") == 0 ? ToastLevel::Warn : ToastLevel::Info;
        Core::InlineString<256> text{args[2]};
        for (size_t i = 3; i < args.Size(); ++i) {
            text.Append(" ");
            text.Append(args[i]);
        }
        Toast(ctx, Origin::Engine, ToastDesc{.level = level, .text = text});
    });

    Register(state, Origin::Engine, "w.record", "`w.record <name>` records the editor camera into <name>.wplay beside the current scene until `w.record stop`", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() < 2) {
            Print(state, state->cameraRecorder.bActive ? Core::InlineString<192>::Format("  recording '%s', %d frames", state->cameraRecorder.name.c_str(), static_cast<int32_t>(state->cameraRecorder.samples.Size())).c_str() : "  usage: record <name> | record stop");
            return;
        }
        if (strcmp(args[1], "stop") == 0) {
            Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.record"};
            const Core::InlineString<512> path = state->cameraRecorder.Stop(ctx, state, registry);
            Print(state, path.IsEmpty() ? "  nothing recorded" : Core::InlineString<512>::Format("  wrote %s", path.c_str()).c_str());
            return;
        }
        if (state->cameraRecorder.Start(ctx, state, args[1])) {
            Print(state, Core::InlineString<192>::Format("  recording '%s'", args[1]).c_str());
        }
        else {
            Print(state, "  already recording or a run is active");
        }
    });

    Register(state, Origin::Engine, "r.framerate_scale", "`r.framerate_scale <x>|auto` overrides the fps / 60 history scale (0.25-4)", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            const float value = std::strtof(args[1], nullptr);
            state->debug.render.framerateScaleOverride = value > 0.0f ? std::clamp(value, 0.25f, 4.0f) : 0.0f;
        }
        const float scale = state->debug.render.framerateScaleOverride;
        Print(state, scale > 0.0f ? Core::InlineString<64>::Format("  framerate_scale %.2f", scale).c_str() : "  framerate_scale auto");
    });

    Register(state, Origin::Engine, "r.asyncqueue", "`r.asyncqueue <0|1>` 0 runs every async pass on the graphics queue so profiler pass timings stop overlapping", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            state->debug.render.bDisableAsyncCompute = std::strtol(args[1], nullptr, 10) == 0;
        }
        Print(state, state->debug.render.bDisableAsyncCompute ? "  asyncqueue 0 (all passes on graphics)" : "  asyncqueue 1");
    });

    Register(state, Origin::Engine, "r.lit", "`r.lit` materials as authored (turns off r.detail_lighting / r.lighting_only)", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->debug.SetMaterialView(Render::MaterialViewMode::Lit);
        Print(state, "  lit");
    });

    Register(state, Origin::Engine, "r.detail_lighting", "`r.detail_lighting` white base colour, no specular, normal maps kept; turns off r.view", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->debug.SetMaterialView(Render::MaterialViewMode::DetailLighting);
        Print(state, "  detail lighting");
    });

    Register(state, Origin::Engine, "r.lighting_only", "`r.lighting_only` white base colour, no specular, no normal maps; turns off r.view", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->debug.SetMaterialView(Render::MaterialViewMode::LightingOnly);
        Print(state, "  lighting only");
    });

    Register(state, Origin::Engine, "r.lod_bias", "`r.lod_bias <0-3>` adds to every instance's picked LOD in the main view and live shadows", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            state->debug.render.lodBias = std::clamp(static_cast<int32_t>(std::strtol(args[1], nullptr, 10)), 0, static_cast<int32_t>(LOD_COUNT) - 1);
        }
        Print(state, Core::InlineString<64>::Format("  lod_bias %d", state->debug.render.lodBias).c_str());
    });

    Register(state, Origin::Engine, "w.fpsmax", "`w.fpsmax <n>` caps the frame rate (15-240); 0 = uncapped", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        Engine::ProjectConfig& config = state->projectConfig;
        if (args.Size() > 1) {
            const int32_t value = static_cast<int32_t>(std::strtol(args[1], nullptr, 10));
            config.bLimitFps = value > 0;
            if (config.bLimitFps) {
                config.frameLimitTarget = std::clamp(value, 15, 240);
            }
        }
        Print(state, config.bLimitFps ? Core::InlineString<64>::Format("  fpsmax %d", config.frameLimitTarget).c_str() : "  fpsmax uncapped");
    });

    Register(state, Origin::Engine, "w.vsync", "`w.vsync off|full|auto|vrr` sets the VSync mode", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        constexpr Core::Array<const char*, 4> MODE_NAMES{"off", "full", "auto", "vrr"};
        Engine::ProjectConfig& config = state->projectConfig;
        if (args.Size() > 1) {
            for (uint32_t i = 0; i < MODE_NAMES.Size(); ++i) {
                if (strcmp(args[1], MODE_NAMES[i]) == 0) { config.vsyncMode = static_cast<Engine::VSyncMode>(i); }
            }
        }
        Print(state, Core::InlineString<64>::Format("  vsync %s", MODE_NAMES[static_cast<uint32_t>(config.vsyncMode)]).c_str());
    });

    Register(state, Origin::Engine, "w.pacing.lead_ms", "`w.pacing.lead_ms <ms>` fixes how long before its target vsync a vsync-paced tick starts (1-50); 0 adapts it to the measured chain", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            const float value = std::strtof(args[1], nullptr);
            state->debug.pacingLeadOverrideMs = value > 0.0f ? std::clamp(value, 1.0f, 50.0f) : 0.0f;
        }
        const double leadMs = static_cast<double>(ctx->framePacingOverride->Planner().LeadInUseUs(state->debug.pacingLeadOverrideMs)) / 1000.0;
        Print(state, Core::InlineString<96>::Format("  pacing.lead_ms %s, in use %.2f", state->debug.pacingLeadOverrideMs > 0.0f ? "fixed" : "adaptive", leadMs).c_str());
    });

    Register(state, Origin::Engine, "w.pacing.interval", "`w.pacing.interval <0-4>` ticks every N vsyncs; 0 picks N from frames missing their vsync", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            state->debug.pacingIntervalOverride = static_cast<uint32_t>(std::clamp(std::atoi(args[1]), 0, 4));
        }
        Print(state, Core::InlineString<96>::Format("  pacing.interval %s, in use %u", state->debug.pacingIntervalOverride > 0 ? "fixed" : "adaptive", ctx->framePacingOverride->Planner().Interval()).c_str());
    });

    Register(state, Origin::Engine, "w.pacing.stats", "`w.pacing.stats` prints the vsync grid, lead, tick to GPU done / shown and stage percentiles over the last second", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        const Engine::PacingSummary s = ctx->framePacingOverride->Summarize(state->debug.pacingLeadOverrideMs);
        const char* source = s.grid.source == Render::VsyncGridSource::Vblank ? "vblank" : "present complete";
        Print(state, Core::InlineString<160>::Format("  grid %.3f ms (%s, %s), every %u vsync(s), lead %.2f ms %s, %u frames", s.grid.periodUs / 1000.0, source, s.grid.bValid ? "locked" : "not locked", s.interval,
                                                     s.leadMs, state->debug.pacingLeadOverrideMs > 0.0f ? "fixed" : "adaptive", s.frames).c_str());
        Print(state, Core::InlineString<160>::Format("  tick -> GPU done  p50 %.2f  p95 %.2f  p99 %.2f ms", s.tickToGpuDoneP50P95P99[0], s.tickToGpuDoneP50P95P99[1], s.tickToGpuDoneP50P95P99[2]).c_str());
        Print(state, Core::InlineString<160>::Format("  tick -> shown     p50 %.2f  p95 %.2f  p99 %.2f ms; %u shown, %u late, %u dropped", s.tickToShownP50P95P99[0], s.tickToShownP50P95P99[1], s.tickToShownP50P95P99[2], s.shown, s.late, s.dropped).c_str());
        Core::InlineString<320> stages("  stages p50/p95:");
        for (uint32_t i = 0; i < Engine::FRAME_STAGE_COUNT; ++i) {
            stages = Core::InlineString<320>::Format("%s%s %s %.1f/%.1f", stages.c_str(), i == 0 ? "" : ",", Engine::FRAME_STAGE_NAMES[i], s.stageP50[i], s.stageP95[i]);
        }
        Print(state, stages.c_str());
    });

    Register(state, Origin::Engine, "w.pacing.stall", "`w.pacing.stall <ms>` stalls the engine thread once after the next tick starts (1-500), to back frames up", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() < 2) {
            Print(state, "  usage: w.pacing.stall <ms>");
            return;
        }
        state->debug.pacingStallMs = std::clamp(std::strtof(args[1], nullptr), 1.0f, 500.0f);
        Print(state, Core::InlineString<64>::Format("  stall of %.0f ms queued", state->debug.pacingStallMs).c_str());
    });

    Register(state, Origin::Engine, "w.window.mode", "`w.window.mode windowed|borderless` sets the window mode, as Alt+Enter toggles it", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() < 2) {
            Print(state, "  usage: w.window.mode windowed|borderless");
            return;
        }
        if (std::strcmp(args[1], "windowed") == 0) { state->requests.windowMode = Engine::WindowModeRequest::Windowed; }
        else if (std::strcmp(args[1], "borderless") == 0) { state->requests.windowMode = Engine::WindowModeRequest::Borderless; }
        else {
            Print(state, "  usage: w.window.mode windowed|borderless");
            return;
        }
        Print(state, Core::InlineString<64>::Format("  window mode %s requested", args[1]).c_str());
    });

    Register(state, Origin::Engine, "w.window.display", "`w.window.display <n>` moves the window to display n, keeping its mode; with no argument logs every display to engine.log", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() < 2) {
            state->requests.bLogDisplays = true;
            Print(state, "  displays logged to engine.log");
            return;
        }
        const long display = std::strtol(args[1], nullptr, 10);
        if (display < 0) {
            Print(state, "  usage: w.window.display <n>");
            return;
        }
        state->requests.windowDisplay = static_cast<int32_t>(display);
        Print(state, Core::InlineString<64>::Format("  move to display %ld requested", display).c_str());
    });

    Register(state, Origin::Engine, "w.physics_timescale", "`w.physics_timescale <x>` runs physics x times faster (0.1-64, at most 64 steps a frame) to settle a scene; prints the awake body count",
             [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() > 1) {
            state->physics.timeScale = std::clamp(std::strtof(args[1], nullptr), 0.1f, 64.0f);
        }
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.physics_timescale"};
        const uint32_t awake = registry.Service<Physics::PhysicsWorld>().GetAwakeBodyCount();
        Print(state, Core::InlineString<96>::Format("  physics_timescale %.2f, %u bodies awake", state->physics.timeScale, awake).c_str());
    });

    Register(state, Origin::Engine, "w.physics_bodies", "Prints physics body counts by motion type, awake and asleep", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/w.physics_bodies"};
        const Physics::BodyCounts b = registry.Service<Physics::PhysicsWorld>().GetBodyCounts();
        Print(state, Core::InlineString<192>::Format("  %u bodies: %u static, kinematic %u (%u awake), dynamic %u (%u awake, %u asleep)", b.total, b.staticBodies, b.kinematic, b.kinematicAwake, b.dynamic,
            b.dynamicAwake, b.dynamic - b.dynamicAwake).c_str());
    });

    Register(state, Origin::Engine, "w.pick", "Print the entity, primitive and material under the mouse cursor", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        const float u = (state->input.mousePositionAbsolute.x - static_cast<float>(ctx->windowContext.viewportOffsetX)) / static_cast<float>(ctx->windowContext.viewportWidth);
        const float v = (state->input.mousePositionAbsolute.y - static_cast<float>(ctx->windowContext.viewportOffsetY)) / static_cast<float>(ctx->windowContext.viewportHeight);
        if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
            Print(state, "  cursor is outside the viewport");
            return;
        }
        Engine::PickPixelState& pick = state->debug.pick;
        pick.u = u;
        pick.v = v;
        ++pick.requestId;
        pick.bPending = true;
        pick.bPrintToConsole = true;
    });

    Register(state, Origin::Engine, "quit", "Shut the engine down", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->requests.bRequestedQuit = true;
        Print(state, "  quitting");
    });

    Register(state, Origin::Engine, "r.view", "`r.view <rdg texture>|off [transform id] [depth|stencil]` shows a render graph texture in the debug visualizer (ids = DebugTransformationType, e.g. 20 = Generate W)", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*> args) {
        if (args.Size() <= 1) {
            static constexpr const char* COMMON_VIEWS[] = {
                "  intermediate_one 52 - demodulated diffuse (denoised); 52 = tonemap, HDR lighting targets clip to white without it",
                "  intermediate_two 52 - demodulated specular (denoised)",
                "  relax_spec_prepass / relax_diff_prepass - RELAX prepass input",
                "  relax_spec_illum / relax_diff_illum - RELAX temporal accumulation",
                "  relax_spec_hist / relax_diff_hist - RELAX history",
                "  relax_history_length, relax_spec_reproj_confidence",
                "  reflection_spec_noisy - raw traced reflections (demodulated)",
                "  gi_gather_resolved, gi_gather_sky_vis_accum",
                "  shading_output - lit color before post",
                "  shadow_origin_offset - world-space shadow terminator lift",
                "  gbuffer_one 10|11|12 - normal / motion vectors / PBR",
                "  gbuffer_two 13 - albedo",
                "  depth_target 1 depth, depth_target 6 stencil",
            };
            Print(state, state->debug.resourceName.IsEmpty() ? "  view off" : Core::InlineString<256>::Format("  view %s", state->debug.resourceName.c_str()).c_str());
            Print(state, "  common targets:");
            for (const char* line : COMMON_VIEWS) {
                Print(state, line);
            }
            return;
        }
        if (strcmp(args[1], "off") == 0) {
            state->debug.resourceName.Clear();
        }
        else {
            Render::DebugViewAspect aspect = Render::DebugViewAspect::None;
            if (args.Size() > 3) {
                if (strcmp(args[3], "depth") == 0) { aspect = Render::DebugViewAspect::Depth; }
                else if (strcmp(args[3], "stencil") == 0) { aspect = Render::DebugViewAspect::Stencil; }
            }
            state->debug.SetView(args[1], args.Size() > 2 ? static_cast<DebugTransformationType>(std::strtoul(args[2], nullptr, 10)) : DebugTransformationType::None, aspect);
        }
        Print(state, state->debug.resourceName.IsEmpty() ? "  view off" : Core::InlineString<256>::Format("  view %s", state->debug.resourceName.c_str()).c_str());
    });

    Register(state, Origin::Engine, "w.system_graph_dump", "Print the next frame's SystemGraph waves and access sets, and write one Graphviz file per phase plus system_graph_all.dot to visualizations/", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        ctx->systemGraph->RequestDump();
        Print(state, "  dumping next frame");
    });

    Register(state, Origin::Engine, "r.log_rdg", "Log the next frame's render graph", [](Engine::EngineContext*, Engine::EngineState* state, Core::Span<const char*>) {
        state->requests.bLogRDG = true;
        Print(state, "  logging next render frame");
    });
}

static void SnapToBottom(const Clay_ScrollContainerData& sd)
{
    sd.scrollPosition->y = -std::max(0.0f, sd.contentDimensions.height - sd.scrollContainerDimensions.height);
}

static bool UpdateScrollFollow(Clay_ElementId id, float& lastContentHeight, bool& bAtBottom, bool forceBottom)
{
    const Clay_ScrollContainerData sd = Clay_GetScrollContainerData(id);
    if (!sd.found) {
        return false;
    }

    const float maxScroll = std::max(0.0f, sd.contentDimensions.height - sd.scrollContainerDimensions.height);
    if (forceBottom || sd.contentDimensions.height != lastContentHeight) {
        if (forceBottom || bAtBottom) {
            SnapToBottom(sd);
        }
        lastContentHeight = sd.contentDimensions.height;
    }
    bAtBottom = sd.scrollPosition->y <= -maxScroll + 1.0f;
    return true;
}

static void UpdateConsoleTabScroll(ConsoleState& c)
{
    if (UpdateScrollFollow(CLAY_ID("Console_Output"), c.consoleLastContentHeight, c.bConsoleAtBottom, c.bScrollToBottom)) {
        c.bScrollToBottom = false;
    }
}

static void UpdateLogTabScroll(ConsoleState& c)
{
    if (UpdateScrollFollow(CLAY_ID("Console_Log"), c.logLastContentHeight, c.bLogAtBottom, c.bLogScrollToBottom)) {
        c.bLogScrollToBottom = false;
    }
}

static void PageScroll(Clay_ElementId id, float direction)
{
    const Clay_ScrollContainerData sd = Clay_GetScrollContainerData(id);
    if (!sd.found) {
        return;
    }
    const float maxScroll = std::max(0.0f, sd.contentDimensions.height - sd.scrollContainerDimensions.height);
    const float page = sd.scrollContainerDimensions.height * 0.9f;
    sd.scrollPosition->y = std::clamp(sd.scrollPosition->y + direction * page, -maxScroll, 0.0f);
}

constexpr float MIN_WINDOW_WIDTH = 400.0f;
constexpr float MIN_WINDOW_HEIGHT = 250.0f;

static void UpdateLogFilters(Engine::EngineContext* ctx, Engine::EngineState* state, ConsoleState& c)
{
    if (!c.bLogFiltersInit) {
        for (bool& f : c.logLevelFilter) { f = true; }
        c.logLevelFilter[0] = false;
        for (bool& f : c.logCategoryFilter) { f = true; }
        for (bool& f : c.gameSubCategoryFilter) { f = true; }
        c.bLogFiltersInit = true;
    }

    for (int i = 0; i < ConsoleState::LOG_LEVEL_COUNT; ++i) {
        const UI::ToggleAction action = UI::ToggleButton(state, CLAY_IDI("Console_LogLevel", i));
        if (action == UI::ToggleAction::Toggled) {
            c.logLevelFilter[i] = !c.logLevelFilter[i];
        }
        else if (action == UI::ToggleAction::Soloed) {
            for (bool& f : c.logLevelFilter) { f = false; }
            c.logLevelFilter[i] = true;
        }
    }

    for (int i = 0; i < static_cast<int>(Utils::LogCategory::Count); ++i) {
        const UI::ToggleAction action = UI::ToggleButton(state, CLAY_IDI("Console_LogCategory", i));
        if (action == UI::ToggleAction::Toggled) {
            c.logCategoryFilter[i] = !c.logCategoryFilter[i];
        }
        else if (action == UI::ToggleAction::Soloed) {
            for (bool& f : c.logCategoryFilter) { f = false; }
            c.logCategoryFilter[i] = true;
        }
    }

    if (ctx->engineLogger) {
        const auto subCategoryNames = ctx->engineLogger->GetImGuiSink()->GetGameSubCategoryNames();
        for (int i = 0; i < static_cast<int>(subCategoryNames.Size()) && i < ConsoleState::MAX_GAME_SUBCATEGORIES; ++i) {
            const UI::ToggleAction action = UI::ToggleButton(state, CLAY_IDI("Console_LogGameSubCategory", i));
            if (action == UI::ToggleAction::Toggled) {
                c.gameSubCategoryFilter[i] = !c.gameSubCategoryFilter[i];
            }
            else if (action == UI::ToggleAction::Soloed) {
                for (bool& f : c.gameSubCategoryFilter) { f = false; }
                c.gameSubCategoryFilter[i] = true;
            }
        }
    }
}

static void UpdateWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ConsoleState& c = state->console;

    const Clay_ElementId inputId = CLAY_ID("Console_Input");
    if (c.bReclaimFocus) {
        c.uiFocus.activeId = inputId.id;
        c.uiFocus.caret = static_cast<int32_t>(strlen(c.input));
        c.bReclaimFocus = false;
    }

    if (UI::IsFocused(c.uiFocus, inputId)) {
        const Engine::TextInputState& ti = state->input.textInput;
        const int32_t prevPos = c.historyPos;
        if (ti.up) {
            if (c.historyPos == -1) {
                c.historyPos = static_cast<int32_t>(c.history.Size()) - 1;
            }
            else if (c.historyPos > 0) {
                --c.historyPos;
            }
        }
        else if (ti.down) {
            if (c.historyPos != -1) {
                ++c.historyPos;
                if (c.historyPos >= static_cast<int32_t>(c.history.Size())) {
                    c.historyPos = -1;
                }
            }
        }
        if (prevPos != c.historyPos) {
            const char* replacement = (c.historyPos >= 0) ? c.history[c.historyPos].c_str() : "";
            const size_t len = std::min(strlen(replacement), sizeof(c.input) - 1);
            memcpy(c.input, replacement, len);
            c.input[len] = '\0';
            c.uiFocus.caret = static_cast<int32_t>(len);
        }
    }

    UI::TitleBar(state, CLAY_ID("Console_TitleBar"), c.windowDrag, c.windowPosition);

    if (UI::ToggleButton(state, CLAY_ID("Console_Tab_Console")) != UI::ToggleAction::None) {
        c.activeTab = 0;
    }
    if (UI::ToggleButton(state, CLAY_ID("Console_Tab_Log")) != UI::ToggleAction::None) {
        if (c.activeTab != 1) {
            c.bLogScrollToBottom = true;
        }
        c.activeTab = 1;
    }
    if (UI::ToggleButton(state, CLAY_ID("Console_Wrap")) != UI::ToggleAction::None) {
        c.bWrapOutput = !c.bWrapOutput;
    }

    const Clay_ElementId activeContentId = c.activeTab == 0 ? CLAY_ID("Console_Output") : CLAY_ID("Console_Log");
    if (state->input.GetActionState(Engine::Actions::ACTION_UI_PAGE_UP).pressed) {
        PageScroll(activeContentId, 1.0f);
    }
    if (state->input.GetActionState(Engine::Actions::ACTION_UI_PAGE_DOWN).pressed) {
        PageScroll(activeContentId, -1.0f);
    }

    if (c.activeTab == 0) {
        UpdateConsoleTabScroll(c);
    }
    else {
        UpdateLogFilters(ctx, state, c);
        UpdateLogTabScroll(c);
    }

    const UI::TextFieldResult res = UI::TextField(ctx, state, registry, c.uiFocus, inputId, c.input, sizeof(c.input));
    if (res.submitted) {
        if (c.input[0] != '\0') {
            PushHistory(c, c.input);
            ExecuteCommand(ctx, state, c.input);
        }
        c.input[0] = '\0';
        c.historyPos = -1;
    }

    if (!UI::IsFocused(c.uiFocus, inputId)) {
        c.uiFocus.activeId = inputId.id;
    }

    UI::DragBehavior(state, CLAY_ID("Console_ResizeHandle"), c.resizeDrag, c.windowSize);
    c.windowSize.x = std::max(c.windowSize.x, MIN_WINDOW_WIDTH);
    c.windowSize.y = std::max(c.windowSize.y, MIN_WINDOW_HEIGHT);
}

static void SnapEditorCameraToGameCamera(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    auto gameCamView = registry.View<Component::GameCameraTag, Component::TransformComponent>();
    auto editorCamView = registry.View<Component::EditorCameraTag, Engine::Mut<Component::TransformComponent>>();
    if (gameCamView.front() == entt::null || editorCamView.front() == entt::null) {
        return;
    }
    const auto& gameT = gameCamView.get<Component::TransformComponent>(gameCamView.front());
    auto& editorT = editorCamView.get<Component::TransformComponent>(editorCamView.front());
    editorT.translation = gameT.translation;
    editorT.rotation = gameT.rotation;
}

static void PrintPickResult(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    const Engine::PickPixelState& pick = state->debug.pick;
    if (!pick.bHit || pick.instanceIndex >= registry.Service<Engine::InstanceStore>().GetWatermark()) {
        Print(state, "  pick: nothing");
        return;
    }
    const Engine::InstanceSource& source = registry.Service<Engine::InstanceStore>()[pick.instanceIndex];
    const entt::entity found = Engine::FindEntity(state, StringID(source.stableId), registry);
    const auto* name = found != entt::null ? registry.TryGet<Engine::Component::NameComponent>(found) : nullptr;
    const Assets::Material* material = registry.Service<Engine::MaterialManager>().GetMaterial(source.materialID);
    Print(state, Core::InlineString<256>::Format("  pick: %s, primitive ordinal %u (index %u, node %u), instance %u", name ? name->name.c_str() : "(no entity)", source.modelPrimitiveOrdinal, source.primitiveIndex, source.sourceNodeIndex, pick.instanceIndex).c_str());
    if (material) {
        const auto& e = material->props.emissiveFactor;
        Print(state, Core::InlineString<256>::Format("  material %s (%016llx), emissive (%.3f, %.3f, %.3f) x %.0f", material->name.c_str(), static_cast<unsigned long long>(source.materialID.id), e[0], e[1], e[2], e[3]).c_str());
    }
    Print(state, Core::InlineString<256>::Format("  emissive light: %s, world (%.3f, %.3f, %.3f)", source.emissiveMeshSlot != ~0u ? "yes" : "no", pick.worldPos.x, pick.worldPos.y, pick.worldPos.z).c_str());
}

static void VerifyLights(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    using Engine::AnalyticLightStore;
    const LightInfo* lights = registry.Service<AnalyticLightStore>().Lights();
    const uint32_t watermark = registry.Service<AnalyticLightStore>().GetWatermark();
    uint32_t owned[MAX_ANALYTIC_LIGHTS / 32] = {};
    uint32_t checked = 0;
    uint32_t stale = 0;
    uint32_t shared = 0;
    uint32_t unslotted = 0;
    uint32_t orphans = 0;
    uint32_t lines = 0;
    auto report = [&](const Core::InlineString<256>& line) {
        if (lines++ < 24) { Print(state, line.c_str()); }
    };
    auto nameOf = [&](entt::entity entity) {
        const auto* name = registry.TryGet<Engine::Component::NameComponent>(entity);
        return name ? name->name.c_str() : "Unnamed";
    };
    auto check = [&](entt::entity entity, uint32_t slot, const LightInfo& expected) {
        if (slot == AnalyticLightStore::INVALID_SLOT || slot >= watermark) {
            ++unslotted;
            return;
        }
        if (owned[slot >> 5] & (1u << (slot & 31u))) {
            ++shared;
            report(Core::InlineString<256>::Format("  shared slot %u: '%s'", slot, nameOf(entity)));
        }
        owned[slot >> 5] |= 1u << (slot & 31u);
        ++checked;
        if (registry.HasAny<Engine::Component::MultiframeDirtyRequest, Engine::Component::DirtyLightRequest>(entity) || memcmp(&lights[slot], &expected, sizeof(LightInfo)) == 0) { return; }
        ++stale;
        const LightInfo& actual = lights[slot];
        report(Core::InlineString<256>::Format("  stale slot %u '%s': store pos (%.2f %.2f %.2f) n (%.2f %.2f %.2f) i %.0f, expected pos (%.2f %.2f %.2f) n (%.2f %.2f %.2f) i %.0f", slot, nameOf(entity),
                                               actual.position.x, actual.position.y, actual.position.z, actual.normal.x, actual.normal.y, actual.normal.z, actual.intensity,
                                               expected.position.x, expected.position.y, expected.position.z, expected.normal.x, expected.normal.y, expected.normal.z, expected.intensity));
    };

    auto hidden = [&](entt::entity entity) { return registry.Has<Engine::Component::ProbeBakeHiddenFlag>(entity); };
    for (const auto& [entity, light, runtime, world] : registry.View<Engine::Component::AreaLightComponent, Engine::Component::AreaLightRuntime, Engine::Component::RenderWorldTransformRuntime>().each()) {
        check(entity, runtime.lightSlot, hidden(entity) ? LightInfo{} : Engine::Component::ComputeAreaLightInfo(world, light, runtime));
    }
    for (const auto& [entity, light, runtime, world] : registry.View<Engine::Component::SphereLightComponent, Engine::Component::SphereLightRuntime, Engine::Component::RenderWorldTransformRuntime>().each()) {
        check(entity, runtime.lightSlot, hidden(entity) ? LightInfo{} : Engine::Component::ComputeSphereLightInfo(world, light, runtime));
    }

    const LightInfo empty{};
    for (uint32_t slot = 0; slot < watermark; ++slot) {
        if ((owned[slot >> 5] & (1u << (slot & 31u))) || memcmp(&lights[slot], &empty, sizeof(LightInfo)) == 0) { continue; }
        ++orphans;
        const LightInfo& orphan = lights[slot];
        report(Core::InlineString<256>::Format("  orphan slot %u: pos (%.2f %.2f %.2f) n (%.2f %.2f %.2f) i %.0f", slot, orphan.position.x, orphan.position.y, orphan.position.z,
                                               orphan.normal.x, orphan.normal.y, orphan.normal.z, orphan.intensity));
    }

    Print(state, Core::InlineString<256>::Format("  %u lights checked, %u stale, %u orphan slots, %u shared slots, %u without a slot; watermark %u", checked, stale, orphans, shared, unslotted, watermark).c_str());
}

void Update(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ConsoleState& c = state->console;

    if (state->debug.pick.bPrintToConsole && !state->debug.pick.bPending) {
        state->debug.pick.bPrintToConsole = false;
        PrintPickResult(ctx, state, registry);
    }

    if (c.bOwnsContext && state->inputContext != Engine::InputContext::Console) {
        c.bOpen = false;
        c.bOwnsContext = false;
        ctx->setTextInputActiveFn(false);
    }

    if (state->input.GetActionState(Engine::Actions::ACTION_TOGGLE_CONSOLE).pressed) {
        c.bOpen = !c.bOpen;
        if (c.bOpen) {
            c.bReclaimFocus = true;
            c.bLogScrollToBottom = true;
            state->input.textInput.chars.Clear();
        }
    }
    if (c.bOpen && state->input.GetActionState(Engine::Actions::ACTION_ESCAPE).pressed) {
        c.bOpen = false;
    }

    if (c.bOpen) {
        UpdateWindow(ctx, state, registry);
    }

    if (c.bOpen && !c.bOwnsContext) {
        c.prevContext = state->inputContext;
        if (c.prevContext == Engine::InputContext::Gameplay) {
            SnapEditorCameraToGameCamera(state, registry);
        }
        state->inputContext = Engine::InputContext::Console;
        ctx->setCursorHiddenFn(false);
        ctx->setTextInputActiveFn(true); // SDL text input is off by default; without this, no SDL_EVENT_TEXT_INPUT ever fires
        c.bOwnsContext = true;
    }
    else if (!c.bOpen && c.bOwnsContext) {
        state->inputContext = c.prevContext;
        ctx->setCursorHiddenFn(c.prevContext == Engine::InputContext::Gameplay);
        ctx->setTextInputActiveFn(false);
        c.bOwnsContext = false;
    }
}

static void DrawConsoleTab(Engine::EngineContext* ctx, const ConsoleState& c)
{
    const Clay_TextElementConfigWrapMode wrapMode = c.bWrapOutput ? CLAY_TEXT_WRAP_WORDS : CLAY_TEXT_WRAP_NONE;

    CLAY(CLAY_ID("Console_Output"), {
         .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .padding = CLAY_PADDING_ALL(4), .childGap = 2, .layoutDirection = CLAY_TOP_TO_BOTTOM },
         .backgroundColor = {20, 20, 24, 255},
         .clip = { .horizontal = !c.bWrapOutput, .vertical = true, .childOffset = Clay_GetScrollOffset() },
         }) {
        for (auto& line : c.lines) {
            const Clay_String text{.isStaticallyAllocated = false, .length = static_cast<int32_t>(line.Size()), .chars = line.c_str()};
            CLAY_TEXT(text, { .textColor = {220, 220, 220, 255}, .fontSize = 14, .wrapMode = wrapMode });
        }
    }
}

constexpr Clay_Color LOG_LAYER_ACTIVE_COLOR = {70, 165, 150, 255};

static void DrawLogFilters(Engine::EngineContext* ctx, Engine::EngineState* state, const ConsoleState& c)
{
    static constexpr const char* LEVEL_NAMES[ConsoleState::LOG_LEVEL_COUNT] = {"Trace", "Debug", "Info", "Warn", "Error", "Critical"};

    CLAY(CLAY_ID("Console_LogLevelRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
        for (int i = 0; i < ConsoleState::LOG_LEVEL_COUNT; ++i) {
            const auto level = static_cast<spdlog::level::level_enum>(i);
            UI::ToggleButtonDraw(state, CLAY_IDI("Console_LogLevel", i), LEVEL_NAMES[i], c.logLevelFilter[i], { .activeColor = LevelColor(level) });
        }
    }

    CLAY(CLAY_ID("Console_LogCategoryRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
        for (int i = 0; i < static_cast<int>(Utils::LogCategory::Count); ++i) {
            UI::ToggleButtonDraw(state, CLAY_IDI("Console_LogCategory", i), Utils::kCategoryNames[i], c.logCategoryFilter[i], { .activeColor = LOG_LAYER_ACTIVE_COLOR });
        }
    }

    if (!ctx->engineLogger) { return; }
    const auto subCategoryNames = ctx->engineLogger->GetImGuiSink()->GetGameSubCategoryNames();
    if (subCategoryNames.Size() == 0) { return; }

    CLAY(CLAY_ID("Console_LogGameSubCategoryRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = {16, 0, 0, 0}, .childGap = 4 } }) {
        for (int i = 0; i < static_cast<int>(subCategoryNames.Size()) && i < ConsoleState::MAX_GAME_SUBCATEGORIES; ++i) {
            UI::ToggleButtonDraw(state, CLAY_IDI("Console_LogGameSubCategory", i), subCategoryNames[i].c_str(), c.gameSubCategoryFilter[i], { .activeColor = LOG_LAYER_ACTIVE_COLOR });
        }
    }
}

static void DrawLogTab(Engine::EngineContext* ctx, Engine::EngineState* state, const ConsoleState& c)
{
    const Clay_TextElementConfigWrapMode wrapMode = c.bWrapOutput ? CLAY_TEXT_WRAP_WORDS : CLAY_TEXT_WRAP_NONE;

    CLAY(CLAY_ID("Console_LogTab"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .childGap = 4, .layoutDirection = CLAY_TOP_TO_BOTTOM } }) {
        DrawLogFilters(ctx, state, c);

        CLAY(CLAY_ID("Console_Log"), {
             .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .padding = CLAY_PADDING_ALL(4), .childGap = 2, .layoutDirection = CLAY_TOP_TO_BOTTOM },
             .backgroundColor = {20, 20, 24, 255},
             .clip = { .horizontal = !c.bWrapOutput, .vertical = true, .childOffset = Clay_GetScrollOffset() },
             }) {
            if (ctx->engineLogger) {
                for (const auto& entry : ctx->engineLogger->GetImGuiSink()->GetEntries()) {
                    if (!c.logLevelFilter[static_cast<int>(entry.level)]) { continue; }

                    const bool hasSubCategory = entry.category == Utils::LogCategory::Game && entry.gameSubCategory >= 0
                        && entry.gameSubCategory < ConsoleState::MAX_GAME_SUBCATEGORIES;
                    if (hasSubCategory) {
                        if (!c.gameSubCategoryFilter[entry.gameSubCategory]) { continue; }
                    }
                    else if (!c.logCategoryFilter[static_cast<int>(entry.category)]) {
                        continue;
                    }

                    const Clay_String text{.isStaticallyAllocated = false, .length = static_cast<int32_t>(entry.message.Size()), .chars = entry.message.c_str()};
                    CLAY_TEXT(text, { .textColor = LevelColor(entry.level), .fontSize = 14, .wrapMode = wrapMode });
                }
            }
        }
    }
}

constexpr uint16_t RESIZE_HANDLE_SIZE = 14;
constexpr uint16_t RESIZE_HANDLE_OFFSET = 2;
constexpr uint16_t WRAP_TOGGLE_HEIGHT = 22;
constexpr uint16_t WRAP_TOGGLE_GAP = 6;
constexpr uint16_t BOTTOM_CONTROLS_CLEARANCE = RESIZE_HANDLE_OFFSET + WRAP_TOGGLE_HEIGHT + 4;

static void DrawWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ConsoleState& c = state->console;

    UI::Panel window(CLAY_ID("Console_Window"), {
         .layout = { .sizing = { CLAY_SIZING_FIXED(c.windowSize.x), CLAY_SIZING_FIXED(c.windowSize.y) }, .padding = {0, 0, 0, BOTTOM_CONTROLS_CLEARANCE}, .layoutDirection = CLAY_TOP_TO_BOTTOM },
         .backgroundColor = {28, 28, 34, 245},
         .cornerRadius = CLAY_CORNER_RADIUS(4),
         .floating = {
             .offset = { c.windowPosition.x, c.windowPosition.y },
             .zIndex = UI::ZIndex::CONSOLE_WINDOW,
             .attachPoints = { .element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
             .attachTo = CLAY_ATTACH_TO_ROOT,
             },
         });

    UI::TitleBarDraw(state, CLAY_ID("Console_TitleBar"), "Console");

    CLAY(CLAY_ID("Console_TabRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28) }, .padding = {6, 6, 4, 4}, .childGap = 4 } }) {
        UI::ToggleButtonDraw(state, CLAY_ID("Console_Tab_Console"), "Console", c.activeTab == 0);
        UI::ToggleButtonDraw(state, CLAY_ID("Console_Tab_Log"), "Log", c.activeTab == 1);
    }

    CLAY(CLAY_ID("Console_Content"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .padding = {6, 6, 4, 4} } }) {
        if (c.activeTab == 0) {
            DrawConsoleTab(ctx, c);
        }
        else {
            DrawLogTab(ctx, state, c);
        }
    }

    CLAY(CLAY_ID("Console_InputRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(32) }, .padding = {6, 6, 4, 4} } }) {
        UI::TextFieldDraw(ctx, state, registry, c.uiFocus, CLAY_ID("Console_Input"), c.input, { .caretZIndex = static_cast<int16_t>(UI::ZIndex::CONSOLE_WINDOW + 1) });
    }

    CLAY(CLAY_ID("Console_ResizeHandle"), {
         .layout = { .sizing = { CLAY_SIZING_FIXED(RESIZE_HANDLE_SIZE), CLAY_SIZING_FIXED(RESIZE_HANDLE_SIZE) } },
         .backgroundColor = {90, 90, 100, 200},
         .cornerRadius = CLAY_CORNER_RADIUS(2),
         .floating = {
             .offset = { -static_cast<float>(RESIZE_HANDLE_OFFSET), -static_cast<float>(RESIZE_HANDLE_OFFSET) },
             .zIndex = static_cast<int16_t>(UI::ZIndex::CONSOLE_WINDOW + 10),
             .attachPoints = { .element = CLAY_ATTACH_POINT_RIGHT_BOTTOM, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM },
             .attachTo = CLAY_ATTACH_TO_PARENT,
             },
         }) {}

    CLAY(CLAY_ID("Console_WrapFloating"), {
         .floating = {
             .offset = { -static_cast<float>(RESIZE_HANDLE_OFFSET + RESIZE_HANDLE_SIZE + WRAP_TOGGLE_GAP), -static_cast<float>(RESIZE_HANDLE_OFFSET) },
             .zIndex = static_cast<int16_t>(UI::ZIndex::CONSOLE_WINDOW + 10),
             .attachPoints = { .element = CLAY_ATTACH_POINT_RIGHT_BOTTOM, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM },
             .attachTo = CLAY_ATTACH_TO_PARENT,
             },
         }) {
        UI::ToggleButtonDraw(state, CLAY_ID("Console_Wrap"), "Wrap", c.bWrapOutput);
    }
}

void Draw(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (state->console.bOpen) {
        DrawWindow(ctx, state, registry);
    }
}
} // Engine::Console
