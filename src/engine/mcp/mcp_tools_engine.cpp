//
// Created by William on 2026-09-05.
//

#include "mcp_tools_engine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "mcp_call_internal.h"
#include "mcp_tool.h"
#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "core/math/constants.h"
#include "core/time/frame_stamp.h"
#include "engine/engine_api.h"
#include "engine/frame_pacing.h"
#include "engine/frame_stage_breakdown.h"
#include "engine/components/camera_components.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/render_components.h"
#include "engine/editor/editor_systems.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/rope_component.h"
#include "engine/components/render/skinned_mesh_component.h"
#include "render/shaders/restir_interop.h"
#include "render/shaders/world_grid_interop.h"
#include "engine/include/engine_context.h"
#include "render/pipelines/pipeline_manager.h"
#include "utils/logging/category_logger.h"
#include "utils/logging/log_category.h"
#include "engine/systems/camera_system.h"
#include "engine/systems/scene_system.h"
#include "physics/physics_world.h"
#include "platform/paths.h"
#include "render/renderer_statistics.h"
#include "render/frame_stamp_ring.h"
#include "render/vsync_grid.h"
#include "render/render-graph/render_graph_resources.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"

namespace Engine::MCP
{
static constexpr int64_t ASSET_QUERY_DEFAULT_LIMIT = 50;
static constexpr int64_t ASSET_QUERY_MAX_LIMIT = 500;
static constexpr int64_t SCENE_QUERY_DEFAULT_LIMIT = 100;
static constexpr int64_t SCENE_QUERY_MAX_LIMIT = 1000;

struct Page
{
    int64_t offset{0};
    int64_t limit{0};
    int64_t matched{0};

    bool Accept()
    {
        const bool bEmit = matched >= offset && matched < offset + limit;
        ++matched;
        return bEmit;
    }
};

static Page ReadPage(const Call& call, const int64_t defaultLimit, const int64_t maxLimit)
{
    Page page{};
    page.offset = std::max<int64_t>(0, call.GetInt("offset", 0));
    page.limit = std::clamp<int64_t>(call.GetInt("limit", defaultLimit), 1, maxLimit);
    return page;
}

static void WritePage(Call& call, const Page& page)
{
    call.SetInt("total", page.matched);
    call.SetInt("offset", page.offset);
    call.SetInt("limit", page.limit);
}

static ToolResult GetFrameTimings(EngineContext* ctx, EngineState*, Call& call)
{
    call.SetInt("gameFrame", static_cast<int64_t>(Core::gGameFrame.load(std::memory_order_relaxed)));
    call.SetInt("renderFrame", static_cast<int64_t>(Core::gRenderFrame.load(std::memory_order_relaxed)));
    call.SetBool("screenshotInFlight", ctx->frameStatus.bScreenshotInFlight);

    const Core::TimeFrame t = ctx->publishedTimeFrame.Get();
    call.BeginObject("cpu");
    call.SetFloat("deltaMs", static_cast<double>(t.deltaTime) * 1000.0);
    call.SetFloat("fps", t.gameFps);
    call.SetFloat("totalTimeS", t.totalTime);
    call.SetInt("frameCount", static_cast<int64_t>(t.frameCount));
    call.End();

    if (!ctx->rendererStatistics) {
        call.SetNull("render");
        call.SetNull("gpu");
        return ToolResult::Complete;
    }
    const Render::RendererStatistics s = ctx->rendererStatistics->GetPublished();

    call.BeginObject("render");
    call.SetFloat("fps", t.renderFps);
    call.SetFloat("wallFrameMs", s.wallFrameMs);
    call.SetFloat("workFrameMs", s.workFrameMs);
    call.SetFloat("gpuWaitMs", s.gpuWaitMs);
    call.SetFloat("presentWaitMs", s.presentWaitMs);
    call.SetFloat("gameWorkMs", ctx->frameStatus.gameWorkMs);
    Core::TimeFrame limiterFrame{};
    limiterFrame.renderWallMs = s.wallFrameMs;
    limiterFrame.renderWorkMs = s.workFrameMs;
    limiterFrame.gpuFrameMs = s.gpuSpanMs;
    limiterFrame.gpuWaitMs = s.gpuWaitMs;
    limiterFrame.presentWaitMs = s.presentWaitMs;
    limiterFrame.gameWorkMs = ctx->frameStatus.gameWorkMs;
    call.SetString("limitedBy", Core::FrameLimiter(limiterFrame));
    call.SetFloat("gpuSpanMs", s.gpuSpanMs);
    call.SetFloat("gpuTotalMs", s.gpuProfile.totalMs);
    call.End();

    call.BeginObject("gpu");
    call.BeginObject("groupsMs");
    for (uint32_t i = 0; i < Render::RENDER_CATEGORY_GROUP_COUNT; ++i) {
        call.SetFloat(Render::RENDER_CATEGORY_GROUP_NAMES[i], s.gpuProfile.groupMs[i]);
    }
    call.End();
    call.BeginObject("passesMs");
    for (uint32_t i = 0; i < Render::RENDER_CATEGORY_BIT_COUNT; ++i) {
        call.SetFloat(Render::RENDER_CATEGORY_NAMES[i], s.gpuProfile.leafMs[i]);
    }
    call.End();
    call.End();

    call.BeginObject("regir");
    call.SetInt("activeCells", s.regir.activeCells);
    call.SetInt("hashCapacity", REGIR_HASH_CAPACITY);
    call.SetInt("insertsFailed", s.regir.insertsFailed);
    call.SetInt("gatherOverflow", s.regir.gatherOverflow);
    call.SetInt("coneRejected", s.regir.coneRejected);
    {
        const Render::ReGIRCursorCell& cursor = s.regir.cursor;
        call.BeginObject("cursorCell");
        call.SetBool("valid", cursor.valid != 0u);
        call.SetInt("level", cursor.level);
        call.BeginArray("cell");
        for (int32_t c : cursor.cell) { call.PushInt(c); }
        call.End();
        call.SetInt("slot", cursor.slot);
        call.SetInt("entryCount", cursor.entryCount);
        call.SetInt("entriesPerCell", REGIR_ENTRIES_PER_CELL);
        call.SetFloat("totalMass", cursor.totalMass);
        call.BeginArray("top");
        for (uint32_t k = 0; k < 8; k++) {
            if (cursor.topKey[k] == ~0u) { continue; }
            const bool bMeshlet = (cursor.topKey[k] & REGIR_KEY_MESHLET) != 0u;
            call.PushObject();
            call.SetInt("key", cursor.topKey[k]);
            call.SetString("kind", bMeshlet ? "meshlet" : "analytic");
            call.SetInt("index", bMeshlet ? (cursor.topKey[k] & ~REGIR_KEY_MESHLET) : cursor.topKey[k]);
            call.SetFloat("share", cursor.topShare[k]);
            call.SetInt("lightCount", cursor.topLightCount[k]);
            call.BeginArray("pos");
            for (uint32_t c = 0; c < 3; c++) { call.PushFloat(cursor.topPos[k * 3 + c]); }
            call.End();
            call.End();
        }
        call.End();
        call.End();
    }
    call.End();

    {
        const Render::WorldGridCursorCell& cursor = s.worldGrid.cursor;
        call.BeginObject("worldGridCursorCell");
        call.SetBool("valid", cursor.valid != 0u);
        call.SetInt("level", cursor.level);
        call.BeginArray("cell");
        for (uint32_t c : cursor.cell) { call.PushInt(c); }
        call.End();
        call.SetInt("flatIndex", cursor.flatIndex);
        call.BeginArray("aabbMin");
        for (float v : cursor.aabbMin) { call.PushFloat(v); }
        call.End();
        call.BeginArray("aabbMax");
        for (float v : cursor.aabbMax) { call.PushFloat(v); }
        call.End();
        call.BeginObject("analytic");
        call.SetInt("kept", cursor.analyticKept);
        call.SetInt("inRange", cursor.analyticInRange);
        call.SetInt("cap", MAX_LIGHTS_PER_WORLD_GRID_CELL);
        call.SetFloat("keptPower", cursor.analyticPower);
        call.BeginArray("top");
        for (uint32_t k = 0; k < 8; k++) {
            if (cursor.topLightIdx[k] == ~0u) { continue; }
            call.PushObject();
            call.SetInt("lightIdx", cursor.topLightIdx[k]);
            call.SetInt("type", cursor.topLightType[k]);
            call.SetFloat("power", cursor.topLightPower[k]);
            call.SetFloat("range", cursor.topLightRange[k]);
            call.BeginArray("pos");
            for (uint32_t c = 0; c < 3; c++) { call.PushFloat(cursor.topLightPos[k * 3 + c]); }
            call.End();
            call.End();
        }
        call.End();
        call.End();
        call.BeginObject("emissiveMeshlets");
        call.SetInt("kept", cursor.meshletKept);
        call.SetInt("inRange", cursor.meshletInRange);
        call.SetInt("cap", MAX_EMISSIVE_MESHLETS_PER_WORLD_GRID_CELL);
        call.SetFloat("keptPower", cursor.meshletPower);
        call.BeginArray("top");
        for (uint32_t k = 0; k < 8; k++) {
            if (cursor.topMeshletIdx[k] == ~0u) { continue; }
            call.PushObject();
            call.SetInt("meshletIdx", cursor.topMeshletIdx[k]);
            call.SetInt("lightCount", cursor.topMeshletLightCount[k]);
            call.SetFloat("power", cursor.topMeshletPower[k]);
            call.BeginArray("center");
            for (uint32_t c = 0; c < 3; c++) { call.PushFloat(cursor.topMeshletCenter[k * 3 + c]); }
            call.End();
            call.End();
        }
        call.End();
        call.End();
        call.End();
    }

    call.BeginObject("culling");
    call.SetInt("visibleMeshlets", s.visibleMeshletCount);
    call.SetInt("instancesCulledFrustum", s.culledInstanceFrustum);
    call.SetInt("instancesCulledContribution", s.culledInstanceContribution);
    call.SetInt("instancesCulledOcclusion", s.culledInstanceOcclusion);
    call.SetInt("meshletsCulledFrustum", s.culledMeshletFrustum);
    call.SetInt("meshletsCulledCone", s.culledMeshletCone);
    call.SetInt("meshletsCulledContribution", s.culledMeshletContribution);
    call.SetInt("meshletsCulledOcclusion", s.culledMeshletOcclusion);
    call.End();

    call.BeginObject("pipelineStats");
    call.SetInt("meshInvocations", static_cast<int64_t>(s.meshInvocations));
    call.SetInt("fragmentInvocations", static_cast<int64_t>(s.fragmentInvocations));
    call.SetInt("computeInvocations", static_cast<int64_t>(s.computeInvocations));
    call.End();

    return ToolResult::Complete;
}

static ToolResult GetLogInfo(EngineContext* ctx, EngineState*, Call& call)
{
    const auto logFile = Platform::GetLogPath() / "engine.log";
    call.SetString("logPath", logFile.c_str());
    call.SetBool("truncatedAtStartup", true);
    call.SetString("flushLevel", "warn");
    call.SetString("frameStampFormat", "[gameFrame|renderFrame]");
    call.SetString("mcpMarkerFormat", "mcp/<callId> begin|end frame=<gameFrame> tool=<name>");

    call.BeginArray("categories");
    for (int i = 0; i < static_cast<int>(Utils::LogCategory::Count); ++i) {
        call.PushString(Utils::CATEGORY_NAMES[i]);
    }
    call.End();

    call.BeginArray("gameSubCategories");
    if (ctx->engineLogger) {
        const auto names = ctx->engineLogger->GetImGuiSink()->GetGameSubCategoryNames();
        for (size_t i = 0; i < names.Size(); ++i) {
            call.PushString(names[i].c_str());
        }
    }
    call.End();

    return ToolResult::Complete;
}

enum class AssetKind : uint8_t
{
    Model,
    SkinnedModel,
    Texture,
    Cubemap,
    Font,
    Scene,
    Prefab,
    All,
    Invalid,
};

static AssetKind ParseAssetKind(const char* s)
{
    if (!s || !*s) { return AssetKind::All; }
    if (strcmp(s, "model") == 0) { return AssetKind::Model; }
    if (strcmp(s, "skinned_model") == 0) { return AssetKind::SkinnedModel; }
    if (strcmp(s, "texture") == 0) { return AssetKind::Texture; }
    if (strcmp(s, "cubemap") == 0) { return AssetKind::Cubemap; }
    if (strcmp(s, "font") == 0) { return AssetKind::Font; }
    if (strcmp(s, "scene") == 0) { return AssetKind::Scene; }
    if (strcmp(s, "prefab") == 0) { return AssetKind::Prefab; }
    return AssetKind::Invalid;
}

static bool NameMatches(const Core::InlineString<128>& name, const std::string_view needle)
{
    return name.Contains(needle, Core::CaseSensitivity::Insensitive);
}

static void BeginAssetEntry(Call& call, const char* type, const uint64_t id, const char* name, const Core::Path& source, const uint64_t contentVersion, const bool bResident)
{
    call.PushObject();
    call.SetString("type", type);
    call.SetString("id", HexId(id).c_str());
    call.SetString("name", name);
    call.SetString("source", source.c_str());
    call.SetInt("contentVersion", static_cast<int64_t>(contentVersion));
    call.SetBool("resident", bResident);
}

static ToolResult QueryAssets(EngineContext* ctx, EngineState* state, Call& call)
{
    const AssetKind kind = ParseAssetKind(call.GetString("type", ""));
    if (kind == AssetKind::Invalid) {
        call.SetError("Unknown asset type; expected one of model, skinned_model, texture, cubemap, font, scene, prefab");
        return ToolResult::Error;
    }
    const std::string_view needle = call.GetString("nameContains", "");
    Page page = ReadPage(call, ASSET_QUERY_DEFAULT_LIMIT, ASSET_QUERY_MAX_LIMIT);
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/query_assets"};
    const AssetManager& am = registry.Service<Engine::AssetManager>();

    call.BeginArray("assets");

    if (kind == AssetKind::All || kind == AssetKind::Model) {
        for (const auto kv : am.GetModelCache()) {
            if (!NameMatches(kv.value.name, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "model", kv.key.id, kv.value.name.c_str(), kv.value.source, kv.value.contentVersion, am.IsModelResident(kv.key));
            call.SetInt("nodeCount", kv.value.nodeCount);
            call.SetInt("meshNodeCount", kv.value.meshNodesCount);
            call.End();
        }
    }
    if (kind == AssetKind::All || kind == AssetKind::SkinnedModel) {
        for (const auto kv : am.GetSkinnedModelCache()) {
            if (!NameMatches(kv.value.name, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "skinned_model", kv.key.id, kv.value.name.c_str(), kv.value.source, kv.value.contentVersion, am.IsSkinnedModelResident(kv.key));
            call.SetInt("nodeCount", kv.value.nodeCount);
            call.SetInt("jointCount", kv.value.jointCount);
            call.SetInt("clipCount", kv.value.clipCount);
            call.SetInt("influences", kv.value.influences);
            call.End();
        }
    }
    if (kind == AssetKind::All || kind == AssetKind::Texture) {
        for (const auto kv : am.GetTextureRegistry()) {
            if (!NameMatches(kv.value.name, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "texture", kv.key.id, kv.value.name.c_str(), kv.value.source, kv.value.contentVersion, am.IsTextureLoaded(kv.key));
            call.SetInt("width", kv.value.width);
            call.SetInt("height", kv.value.height);
            call.SetInt("mipCount", kv.value.mipCount);
            call.SetBool("ungenerated", kv.value.bUngenerated);
            call.End();
        }
    }
    if (kind == AssetKind::All || kind == AssetKind::Cubemap) {
        for (const auto kv : am.GetCubemapCache()) {
            if (!NameMatches(kv.value.name, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "cubemap", kv.key.id, kv.value.name.c_str(), kv.value.source, kv.value.contentVersion, am.IsCubemapLoaded(kv.key));
            call.SetInt("width", kv.value.width);
            call.SetInt("height", kv.value.height);
            call.SetInt("mipCount", kv.value.mipCount);
            call.End();
        }
    }
    if (kind == AssetKind::All || kind == AssetKind::Font) {
        for (const auto kv : am.GetFontCache()) {
            if (!NameMatches(kv.value.name, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "font", kv.key.id, kv.value.name.c_str(), kv.value.source, kv.value.contentVersion, am.IsFontResident(kv.key));
            call.End();
        }
    }
    if (kind == AssetKind::All || kind == AssetKind::Scene) {
        for (const auto kv : am.GetSceneCache()) {
            if (!NameMatches(kv.value.sceneName, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "scene", kv.key.id, kv.value.sceneName.c_str(), kv.value.source, kv.value.contentVersion, state->scene.currentSceneId == kv.key);
            call.SetInt("entityCount", kv.value.entityCount);
            call.End();
        }
    }
    if (kind == AssetKind::All || kind == AssetKind::Prefab) {
        for (const auto kv : am.GetPrefabCache()) {
            if (!NameMatches(kv.value.prefabName, needle) || !page.Accept()) { continue; }
            BeginAssetEntry(call, "prefab", kv.key.id, kv.value.prefabName.c_str(), kv.value.source, kv.value.contentVersion, false);
            call.SetInt("componentCount", kv.value.componentCount);
            call.End();
        }
    }

    call.End();
    WritePage(call, page);
    return ToolResult::Complete;
}

static ToolResult QueryScene(EngineContext* ctx, EngineState* state, Call& call)
{
    Page page = ReadPage(call, SCENE_QUERY_DEFAULT_LIMIT, SCENE_QUERY_MAX_LIMIT);
    const bool bIncludeComponents = call.GetBool("includeComponents", true);
    const char* withComponent = call.GetString("withComponent", "");

    const ComponentRegistry& components = state->componentRegistry;
    const ComponentEntry* filter = nullptr;
    if (*withComponent) {
        const size_t* index = components.registryMapping.Find(StringID(Hash(withComponent, strlen(withComponent))));
        if (!index || !components.registry[*index].has) {
            call.SetError("Unknown component type; names are the registered COMPONENT_NAME strings, e.g. NameComponent");
            return ToolResult::Error;
        }
        filter = &components.registry[*index];
    }

    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/query_scene"};
    int64_t aliveCount = 0;
    for ([[maybe_unused]] const entt::entity e : registry.View<entt::entity>()) {
        ++aliveCount;
    }

    call.BeginArray("entities");
    for (const auto kv : state->stableIdToEntityMap) {
        const entt::entity e = kv.value;
        if (!registry.Valid(e)) { continue; }
        if (filter && !filter->has(ctx, state, registry, e)) { continue; }
        if (!page.Accept()) { continue; }

        call.PushObject();
        call.SetString("stableId", HexId(kv.key.id).c_str());
        call.SetInt("entity", static_cast<int64_t>(entt::to_integral(e)));
        if (bIncludeComponents) {
            call.BeginArray("components");
            for (size_t i = 0; i < components.registry.Size(); ++i) {
                const ComponentEntry& entry = components.registry[i];
                if (entry.has && entry.has(ctx, state, registry, e)) {
                    call.PushString(entry.name);
                }
            }
            call.End();
        }
        call.End();
    }
    call.End();

    WritePage(call, page);
    call.SetInt("entityCount", aliveCount);
    call.SetInt("stableEntityCount", static_cast<int64_t>(state->stableIdToEntityMap.Size()));
    call.SetString("sceneId", HexId(state->scene.currentSceneId.id).c_str());
    call.SetString("sceneName", state->scene.currentSceneName.c_str());
    return ToolResult::Complete;
}

static constexpr int64_t MAX_SCREENSHOT_BURST_FRAMES = 120;

static ToolResult CaptureScreenshot(EngineContext* ctx, EngineState* state, Call& call)
{
    if (ctx->frameStatus.bRenderingDisabled) {
        call.SetError("Running with --headless: nothing renders, so there is nothing to capture");
        return ToolResult::Error;
    }
    if (ctx->frameStatus.bScreenshotInFlight || state->requests.bWantsScreenshot || state->requests.screenshotBurstRemaining > 0) {
        call.SetError("A screenshot is already in flight; poll get_engine_status.screenshotInFlight until it clears");
        return ToolResult::Error;
    }

    const int32_t frames = static_cast<int32_t>(std::clamp<int64_t>(call.GetInt("frames", 1), 1, MAX_SCREENSHOT_BURST_FRAMES));
    std::string_view base = call.GetString("path", "");
    Core::InlineString<512> defaultBase{};
    if (base.empty()) {
        const auto filename = Core::InlineString<64>::Format("mcp_%llu", static_cast<unsigned long long>(Core::gGameFrame.load(std::memory_order_relaxed)));
        const Core::Path full = Platform::GetUserDataPath() / "screenshots" / filename.c_str();
        defaultBase = Core::InlineString<512>(std::string_view(full.c_str()));
        base = defaultBase.View();
    }
    else if (base.ends_with(".png")) {
        base.remove_suffix(4);
    }

    if (frames > 1) {
        state->requests.screenshotBurstBase = Core::InlineString<512>(base);
        state->requests.screenshotBurstRemaining = frames;
        state->requests.screenshotBurstIndex = 0;
        call.SetString("path", Core::InlineString<512>::Format("%s_000.png", state->requests.screenshotBurstBase.c_str()).c_str());
    }
    else {
        state->requests.screenshotPath = Core::InlineString<512>(base);
        state->requests.screenshotPath.Append(".png");
        state->requests.bWantsScreenshot = true;
        call.SetString("path", state->requests.screenshotPath.c_str());
    }

    call.SetInt("frames", frames);
    call.SetBool("inFlight", true);
    return ToolResult::Complete;
}

static ToolResult GetCamera(EngineContext*, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/get_camera"};
    auto camView = registry.View<Component::EditorCameraTag, Component::TransformComponent>();
    const entt::entity camEntity = camView.front();
    if (camEntity == entt::null) {
        call.SetError("No editor camera in the registry");
        return ToolResult::Error;
    }
    const Component::TransformComponent& transform = camView.get<Component::TransformComponent>(camEntity);
    const glm::vec3 forward = transform.rotation * WORLD_FORWARD;

    call.BeginArray("translation");
    for (int32_t i = 0; i < 3; ++i) { call.PushFloat(transform.translation[i]); }
    call.End();
    call.BeginArray("rotationWXYZ");
    call.PushFloat(transform.rotation.w);
    call.PushFloat(transform.rotation.x);
    call.PushFloat(transform.rotation.y);
    call.PushFloat(transform.rotation.z);
    call.End();
    call.BeginArray("forward");
    for (int32_t i = 0; i < 3; ++i) { call.PushFloat(forward[i]); }
    call.End();
    call.SetFloat("fovDegrees", state->projectConfig.editorCameraFovDegrees);
    return ToolResult::Complete;
}

static ToolResult SetCamera(EngineContext*, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/set_camera"};
    auto camView = registry.View<Component::EditorCameraTag, Component::CameraRuntime, Engine::Mut<Component::TransformComponent>>();
    const entt::entity camEntity = camView.front();
    if (camEntity == entt::null) {
        call.SetError("No editor camera in the registry");
        return ToolResult::Error;
    }
#if !WILL_EDITOR
    EnableDebugCamera(state, registry);
#endif
    auto& transform = camView.get<Component::TransformComponent>(camEntity);

    const glm::vec3 translation{static_cast<float>(call.GetFloat("x", transform.translation.x)), static_cast<float>(call.GetFloat("y", transform.translation.y)),
                                static_cast<float>(call.GetFloat("z", transform.translation.z))};
    glm::quat rotation = transform.rotation;
    if (call.HasArg("targetX") || call.HasArg("targetY") || call.HasArg("targetZ")) {
        const glm::vec3 target{static_cast<float>(call.GetFloat("targetX", 0.0)), static_cast<float>(call.GetFloat("targetY", 0.0)), static_cast<float>(call.GetFloat("targetZ", 0.0))};
        const glm::vec3 toTarget = target - translation;
        if (glm::dot(toTarget, toTarget) < POSITION_EPSILON * POSITION_EPSILON) {
            call.SetError("target equals the camera position");
            return ToolResult::Error;
        }
        const glm::vec3 direction = glm::normalize(toTarget);
        rotation = glm::quatLookAt(direction, glm::abs(direction.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : WORLD_UP);
    }
    else if (call.HasArg("qw")) {
        const glm::quat q{static_cast<float>(call.GetFloat("qw", 1.0)), static_cast<float>(call.GetFloat("qx", 0.0)), static_cast<float>(call.GetFloat("qy", 0.0)),
                          static_cast<float>(call.GetFloat("qz", 0.0))};
        if (glm::dot(q, q) < DIVISION_EPSILON * DIVISION_EPSILON) {
            call.SetError("rotation quaternion is zero");
            return ToolResult::Error;
        }
        rotation = glm::normalize(q);
    }
    if (call.HasArg("fovDegrees")) {
        state->projectConfig.editorCameraFovDegrees = glm::clamp(static_cast<float>(call.GetFloat("fovDegrees", 60.0)), 5.0f, 150.0f);
    }

    transform.translation = translation;
    transform.rotation = rotation;
    state->requests.RequestRenderReset(Render::RenderReset::Cut);
    return GetCamera(nullptr, state, call);
}

static ToolResult SelectEntities(EngineContext*, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/select_entities"};
    Core::InlineVector<uint64_t, 64> missing;
    state->editor.selectedFolders.Clear();
    state->editor.selectedEntities.Clear();
    glm::vec3 centroid{0.0f};
    const uint32_t count = call.GetArraySize("ids");
    call.BeginArray("selected");
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t raw = 0;
        const entt::entity entity = ParseHexId(call.GetArrayString("ids", i), raw) ? FindEntity(state, StringID(raw), registry) : entt::null;
        if (entity == entt::null) {
            if (!missing.IsFull()) { missing.PushBack(raw); }
            continue;
        }
        state->editor.selectedEntities.PushBack(entity);
        centroid += Component::ComputeWorldTransform(registry, entity).translation;
        call.PushString(HexId(raw).c_str());
    }
    call.End();
    call.BeginArray("missing");
    for (const uint64_t raw : missing) { call.PushString(HexId(raw).c_str()); }
    call.End();

    const size_t selected = state->editor.selectedEntities.Size();
    if (selected > 0 && call.GetBool("focus", false)) {
        auto camView = registry.View<Component::EditorCameraTag, Engine::Mut<Component::TransformComponent>>();
        if (const entt::entity camEntity = camView.front(); camEntity != entt::null) {
            auto& transform = camView.get<Component::TransformComponent>(camEntity);
            const glm::vec3 forward = transform.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
            transform.translation = centroid / static_cast<float>(selected) - forward * static_cast<float>(call.GetFloat("distance", 6.0));
            state->requests.RequestRenderReset(Render::RenderReset::Cut);
        }
    }
    return ToolResult::Complete;
}

static ToolResult DeleteEntities(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/delete_entities"};
    Core::InlineVector<uint64_t, 64> missing;
    state->editor.selectedFolders.Clear();
    state->editor.selectedEntities.Clear();
    const uint32_t count = call.GetArraySize("ids");
    call.BeginArray("deleted");
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t raw = 0;
        const entt::entity entity = ParseHexId(call.GetArrayString("ids", i), raw) ? FindEntity(state, StringID(raw), registry) : entt::null;
        if (entity == entt::null) {
            if (!missing.IsFull()) { missing.PushBack(raw); }
            continue;
        }
        state->editor.selectedEntities.PushBack(entity);
        call.PushString(HexId(raw).c_str());
    }
    call.End();
    call.BeginArray("missing");
    for (const uint64_t raw : missing) { call.PushString(HexId(raw).c_str()); }
    call.End();
    DeleteSelectedEntities(ctx, state, registry);
    return ToolResult::Complete;
}

static ToolResult Raycast(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/raycast"};
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    const uint32_t count = call.GetArraySize("rays") / 6;
    uint32_t ignoredLayers = 0;
    for (uint32_t i = 0; i < call.GetArraySize("ignoreLayers"); ++i) {
        ignoredLayers |= Physics::Layers::Bit(static_cast<uint16_t>(call.GetArrayFloat("ignoreLayers", i)));
    }
    call.BeginArray("hits");
    for (uint32_t i = 0; i < count; ++i) {
        glm::vec3 ray[2];
        for (uint32_t k = 0; k < 6; ++k) { ray[k / 3][k % 3] = static_cast<float>(call.GetArrayFloat("rays", i * 6 + k)); }
        Physics::CastHit hit;
        call.PushObject();
        if (!physics.CastRay(ray[0], ray[1], hit, {}, ignoredLayers)) {
            call.SetBool("hit", false);
            call.End();
            continue;
        }
        const glm::vec3 point = ray[0] + ray[1] * hit.fraction;
        const entt::entity entity = Component::EntityFromBodyUserData(registry, physics.GetUserData(hit.body));
        const auto* stable = entity != entt::null ? registry.TryGet<Component::StableIdComponent>(entity) : nullptr;
        call.SetBool("hit", true);
        call.SetFloat("fraction", hit.fraction);
        call.BeginArray("point");
        for (int32_t k = 0; k < 3; ++k) { call.PushFloat(point[k]); }
        call.End();
        call.BeginArray("normal");
        for (int32_t k = 0; k < 3; ++k) { call.PushFloat(hit.normal[k]); }
        call.End();
        if (stable) { call.SetString("stableId", HexId(stable->id.id).c_str()); } else { call.SetNull("stableId"); }
        call.End();
    }
    call.End();
    return ToolResult::Complete;
}

static ToolResult LoadScene(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/load_scene"};
    const char* name = call.GetString("name", "");
    if (!*name) {
        call.SetError("Missing name: a scene name or its 16 hex digit id");
        return ToolResult::Error;
    }
    if (!state->editor.modifiedScenes.IsEmpty() && !call.GetBool("discardChanges", false)) {
        call.SetError("A loaded scene has unsaved changes; pass discardChanges true to drop them");
        return ToolResult::Error;
    }

    StringID sceneId{};
    uint64_t raw = 0;
    if (ParseHexId(name, raw) && registry.Assets().GetSceneMetadata(StringID(raw))) {
        sceneId = StringID(raw);
    }
    else {
        uint32_t matchCount = 0;
        for (const auto& kv : registry.Assets().GetSceneCache()) {
            if (kv.value.sceneName == name) {
                sceneId = kv.key;
                ++matchCount;
            }
        }
        if (matchCount == 0) {
            call.SetError("No registered scene has that name or id; run the console command rescan after writing a new file, then check query_assets");
            return ToolResult::Error;
        }
        if (matchCount > 1) {
            call.SetError("More than one scene has that name; pass the hex id");
            return ToolResult::Error;
        }
    }

    if (!LoadSceneExclusive(ctx, state, registry, sceneId)) {
        call.SetError("Scene failed to load; see engine.log");
        return ToolResult::Error;
    }
    call.SetString("sceneId", HexId(sceneId.id).c_str());
    call.SetString("sceneName", state->scene.currentSceneName.c_str());
    return ToolResult::Complete;
}

using CadenceValues = Core::InlineVector<float, Engine::FrameCadence::CAPACITY>;

/** p is 0..1, nearest rank; sorts values. */
static float Percentile(CadenceValues& values, float p)
{
    if (values.Size() == 0) { return 0.0f; }
    std::sort(values.begin(), values.end());
    const size_t rank = std::min(values.Size() - 1, static_cast<size_t>(p * static_cast<float>(values.Size() - 1) + 0.5f));
    return values[rank];
}

/** Writes min/p1/p5/p50/p95/p99/max, mean and stddev, plus how many values sit more than a quarter off the median. */
static void WriteDistribution(Call& call, const char* key, const CadenceValues& source)
{
    CadenceValues values = source;
    call.BeginObject(key);
    call.SetInt("n", static_cast<int64_t>(values.Size()));
    if (values.Size() > 0) {
        double sum = 0.0;
        for (const float v : values) { sum += v; }
        const double mean = sum / static_cast<double>(values.Size());
        double variance = 0.0;
        for (const float v : values) { variance += (v - mean) * (v - mean); }
        call.SetFloat("mean", mean);
        call.SetFloat("stddev", std::sqrt(variance / static_cast<double>(values.Size())));
        call.SetFloat("min", Percentile(values, 0.0f));
        call.SetFloat("p1", Percentile(values, 0.01f));
        call.SetFloat("p5", Percentile(values, 0.05f));
        const float median = Percentile(values, 0.5f);
        call.SetFloat("p50", median);
        call.SetFloat("p95", Percentile(values, 0.95f));
        call.SetFloat("p99", Percentile(values, 0.99f));
        call.SetFloat("max", Percentile(values, 1.0f));
        int64_t offQuarter = 0;
        for (const float v : values) {
            if (std::abs(v - median) > 0.25f * median) { ++offQuarter; }
        }
        call.SetInt("offMedianOver25Pct", offQuarter);
    }
    call.End();
}

static ToolResult GetFrameCadence(EngineContext* ctx, EngineState* state, Call& call)
{
    constexpr float MOVE_EPSILON_MM = 0.01f;
    constexpr float TURN_EPSILON_DEG = 0.001f;
    constexpr float MISSED_FLIP_RATIO = 1.5f;

    const Engine::FrameCadence& cadence = ctx->framePacingOverride->Cadence();
    const size_t sampleCount = cadence.samples.GetSize();
    if (sampleCount < 2) {
        call.SetError("Fewer than two handoffs recorded");
        return ToolResult::Error;
    }
    const uint32_t frames = static_cast<uint32_t>(std::clamp<int64_t>(call.GetInt("frames", 512), 2, static_cast<int64_t>(sampleCount)));
    const bool bSamples = call.GetBool("samples", false);

    CadenceValues interval{};
    CadenceValues contentDt{};
    CadenceValues contentMinusInterval{};
    CadenceValues gameWait{};
    CadenceValues moveMm{};
    CadenceValues turnDeg{};
    CadenceValues moveSpeed{};
    CadenceValues shownInterval{};
    CadenceValues tickToShown{};
    CadenceValues handoffToShown{};
    CadenceValues tickToGpuDone{};
    CadenceValues gpuDoneToShown{};
    Core::Array<CadenceValues, Engine::FRAME_STAGE_COUNT> stages{};
    Core::Array<int64_t, 4> tickHistogram{};

    Engine::FrameStageSnapshot snapshot{};
    const Render::VsyncGrid grid = ctx->vsyncGrid->Read();
    snapshot.Capture(ctx->frameStageStamps, grid);

    const size_t first = sampleCount - frames;
    if (bSamples) { call.BeginArray("samples"); }
    for (uint32_t i = 1; i < frames; ++i) {
        const Engine::FrameCadenceSample& prev = cadence.samples.GetAt(first + i - 1);
        const Engine::FrameCadenceSample& cur = cadence.samples.GetAt(first + i);
        const float intervalMs = static_cast<float>(cur.handoffUs - prev.handoffUs) / 1000.0f;
        const float move = glm::length(cur.cameraPos - prev.cameraPos) * 1000.0f;
        const float turn = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(cur.cameraForward), glm::normalize(prev.cameraForward)), -1.0f, 1.0f)));

        interval.PushBack(intervalMs);
        contentDt.PushBack(cur.contentDtMs);
        contentMinusInterval.PushBack(cur.contentDtMs - intervalMs);
        gameWait.PushBack(cur.gameWaitMs);
        tickHistogram[std::min(cur.ticks, 3u)]++;
        if (move > MOVE_EPSILON_MM) {
            moveMm.PushBack(move);
            if (cur.contentDtMs > 0.0f) { moveSpeed.PushBack(move / cur.contentDtMs); }
        }
        if (turn > TURN_EPSILON_DEG) { turnDeg.PushBack(turn); }

        const Render::FrameStamp* curShown = snapshot.Shown(cur.renderFrame);
        const Render::FrameStamp* prevShown = snapshot.Shown(prev.renderFrame);
        const Render::FrameStamp* curGpuDone = snapshot.GpuDone(cur.renderFrame);
        const Engine::FrameStageTimes times = snapshot.Times(cur.renderFrame, cur.tickStartUs, cur.handoffUs);
        const float shownIntervalMs = curShown && prevShown ? static_cast<float>(curShown->us - prevShown->us) / 1000.0f : -1.0f;
        const float tickToShownMs = curShown ? static_cast<float>(curShown->us - cur.tickStartUs) / 1000.0f : -1.0f;
        const float tickToGpuDoneMs = curGpuDone ? static_cast<float>(curGpuDone->us - cur.tickStartUs) / 1000.0f : -1.0f;
        if (curGpuDone) {
            tickToGpuDone.PushBack(tickToGpuDoneMs);
            if (curShown) { gpuDoneToShown.PushBack(static_cast<float>(curShown->us - curGpuDone->us) / 1000.0f); }
        }
        if (shownIntervalMs >= 0.0f) { shownInterval.PushBack(shownIntervalMs); }
        if (curShown) {
            tickToShown.PushBack(tickToShownMs);
            handoffToShown.PushBack(static_cast<float>(curShown->us - cur.handoffUs) / 1000.0f);
        }
        for (uint32_t stage = 0; stage < Engine::FRAME_STAGE_COUNT; ++stage) {
            if (times.ms[stage] >= 0.0f) { stages[stage].PushBack(times.ms[stage]); }
        }

        if (bSamples) {
            call.PushArray();
            call.PushFloat(intervalMs);
            call.PushFloat(cur.contentDtMs);
            call.PushInt(cur.ticks);
            call.PushFloat(cur.gameWaitMs);
            call.PushFloat(move);
            call.PushFloat(turn);
            call.PushFloat(shownIntervalMs);
            call.PushFloat(tickToShownMs);
            call.PushFloat(tickToGpuDoneMs);
            for (const float ms : times.ms) { call.PushFloat(ms); }
            call.End();
        }
    }
    if (bSamples) { call.End(); }

    call.SetString("sampleColumns", "handoffIntervalMs, contentDtMs, ticks, gameWaitMs, cameraMoveMm, cameraTurnDeg, shownIntervalMs, tickToShownMs, tickToGpuDoneMs, then the stage ms in stages order (-1 = not reached yet or not recorded)");
    call.SetInt("frames", frames - 1);
    call.SetInt("shownMatched", static_cast<int64_t>(tickToShown.Size()));
    const int32_t frameLimit = state->playtest.frameLimit > 0 ? state->playtest.frameLimit : (state->projectConfig.bLimitFps ? state->projectConfig.frameLimitTarget : 0);
    call.BeginObject("vsyncGrid");
    call.SetBool("valid", grid.bValid);
    call.SetFloat("periodMs", grid.periodUs / 1000.0);
    call.SetInt("generation", grid.generation);
    call.SetString("source", grid.source == Render::VsyncGridSource::Vblank ? "vblank" : "presentComplete");
    call.SetInt("frameLimit", frameLimit);
    const bool bSnapFrameLimit = state->projectConfig.vsyncMode == VSyncMode::Auto && state->debug.pacingIntervalOverride == 0;
    const bool bPacedMode = state->projectConfig.vsyncMode != VSyncMode::Off && state->projectConfig.vsyncMode != VSyncMode::Vrr;
    call.SetBool("vsyncTicks", bPacedMode && FramePacing::UsesVsyncTicks(grid, frameLimit, bSnapFrameLimit));
    call.SetBool("sourceDown", grid.bSourceDown);
    call.SetInt("interval", ctx->framePacingOverride->Planner().Interval());
    call.SetFloat("leadMs", static_cast<double>(ctx->framePacingOverride->Planner().LeadInUseUs(state->debug.pacingLeadOverrideMs)) / 1000.0);
    call.SetBool("leadAdaptive", state->debug.pacingLeadOverrideMs <= 0.0f);
    call.End();
    CadenceValues sortedShownInterval = shownInterval;
    const float refreshMs = Percentile(sortedShownInterval, 0.5f);
    int64_t missedFlips = 0;
    int64_t missedRefreshes = 0;
    for (const float v : shownInterval) {
        if (refreshMs > 0.0f && v > MISSED_FLIP_RATIO * refreshMs) {
            ++missedFlips;
            missedRefreshes += static_cast<int64_t>(std::lround(v / refreshMs)) - 1;
        }
    }
    call.SetFloat("refreshMs", refreshMs);
    call.SetInt("missedFlips", missedFlips);
    call.SetInt("missedRefreshes", missedRefreshes);
    WriteDistribution(call, "shownIntervalMs", shownInterval);
    WriteDistribution(call, "tickToShownMs", tickToShown);
    WriteDistribution(call, "handoffToShownMs", handoffToShown);
    WriteDistribution(call, "tickToGpuDoneMs", tickToGpuDone);
    WriteDistribution(call, "gpuDoneToShownMs", gpuDoneToShown);
    call.BeginObject("stagesMs");
    for (uint32_t stage = 0; stage < Engine::FRAME_STAGE_COUNT; ++stage) {
        WriteDistribution(call, Engine::FRAME_STAGE_NAMES[stage], stages[stage]);
    }
    call.End();
    WriteDistribution(call, "handoffIntervalMs", interval);
    WriteDistribution(call, "contentDtMs", contentDt);
    WriteDistribution(call, "contentDtMinusIntervalMs", contentMinusInterval);
    WriteDistribution(call, "gameWaitMs", gameWait);
    WriteDistribution(call, "cameraMoveMm", moveMm);
    WriteDistribution(call, "cameraMoveMmPerContentMs", moveSpeed);
    WriteDistribution(call, "cameraTurnDeg", turnDeg);
    call.BeginObject("ticksPerHandoff");
    call.SetInt("0", tickHistogram[0]);
    call.SetInt("1", tickHistogram[1]);
    call.SetInt("2", tickHistogram[2]);
    call.SetInt("3+", tickHistogram[3]);
    call.End();
    return ToolResult::Complete;
}

static ToolResult GetDeformJobs(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/get_deform_jobs"};
    const DeformStore& store = registry.Service<DeformStore>();
    if (!store.IsInitialized()) {
        call.SetError("Deform store is not initialized");
        return ToolResult::Error;
    }

    const Core::Span<const uint32_t> slots = store.LastJobSlots();
    const auto ownerOf = [&registry](uint32_t slot, const char*& kind) -> entt::entity {
        for (const auto [entity, run] : registry.View<Component::SkinnedMeshRuntime>().each()) {
            for (const uint32_t owned : run.deformSlots) {
                if (owned == slot) {
                    kind = "skin";
                    return entity;
                }
            }
        }
        for (const auto [entity, run] : registry.View<Component::RopeRuntime>().each()) {
            for (const uint32_t owned : run.deformSlots) {
                if (owned == slot) {
                    kind = "rope";
                    return entity;
                }
            }
        }
        return entt::null;
    };

    call.SetInt("jobs", static_cast<int64_t>(slots.Size()));
    call.BeginArray("slots");
    for (const uint32_t slot : slots) {
        const DeformStore::SlotSummary summary = store.GetSlotSummary(slot);
        const char* kind = "unowned";
        const entt::entity entity = ownerOf(slot, kind);
        call.PushObject();
        call.SetInt("slot", slot);
        call.SetString("owner", kind);
        call.SetString("deformer", summary.deformer == DEFORMER_SKIN ? "skin" : "rope");
        call.SetInt("lod", summary.lod);
        call.SetInt("pickedLod", summary.pickedLod);
        call.SetInt("versions", summary.versions);
        const auto* stable = entity != entt::null ? registry.TryGet<Component::StableIdComponent>(entity) : nullptr;
        const auto* name = entity != entt::null ? registry.TryGet<Component::NameComponent>(entity) : nullptr;
        if (stable) { call.SetString("stableId", HexId(stable->id.id).c_str()); } else { call.SetNull("stableId"); }
        call.SetString("name", name ? name->name.c_str() : "");
        call.End();
    }
    call.End();
    return ToolResult::Complete;
}

static ToolResult SaveSceneTool(EngineContext* ctx, EngineState* state, Call& call)
{
    if (IsRunning(state)) {
        call.SetError("Cannot save while playing or simulating; set_run_mode edit first");
        return ToolResult::Error;
    }
    if (!ctx->bGameLoaded) {
        call.SetError("game.dll is not loaded; saving now would drop game components");
        return ToolResult::Error;
    }
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/save_scene"};
    if (call.GetBool("all", false)) { SaveModifiedScenes(ctx, state, registry); }
    else { SaveEditorScene(ctx, state, registry, state->scene.currentSceneId); }
    call.SetString("sceneId", HexId(state->scene.currentSceneId.id).c_str());
    call.SetString("sceneName", state->scene.currentSceneName.c_str());
    call.SetInt("unsavedScenes", static_cast<int64_t>(state->editor.modifiedScenes.Size()));
    return ToolResult::Complete;
}

static ToolResult PickPixel(EngineContext* ctx, EngineState* state, Call& call)
{
    PickPixelState& pick = state->debug.pick;

    if (ctx->frameStatus.bRenderingDisabled) {
        call.SetError("Running with --headless: nothing renders, so there is no pixel to pick");
        return ToolResult::Error;
    }

    if (call.HasArg("u") || call.HasArg("v")) {
        const double u = call.GetFloat("u", -1.0);
        const double v = call.GetFloat("v", -1.0);
        if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
            call.SetError("u and v must both be given and lie in 0..1, measured from the top-left of the viewport image");
            return ToolResult::Error;
        }
        pick.u = static_cast<float>(u);
        pick.v = static_cast<float>(v);
        ++pick.requestId;
        pick.bPending = true;
        call.SetInt("requestId", pick.requestId);
        call.SetBool("pending", true);
        return ToolResult::Complete;
    }

    call.SetInt("requestId", pick.requestId);
    const bool bResolved = pick.requestId != 0u && !pick.bPending;
    call.SetBool("resolved", bResolved);
    if (!bResolved || !pick.bHit) {
        call.SetBool("hit", false);
        return ToolResult::Complete;
    }

    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/pick_pixel"};
    const InstanceStore& store = registry.Service<InstanceStore>();
    if (pick.instanceIndex >= store.GetWatermark()) {
        call.SetBool("hit", false);
        call.SetBool("stale", true);
        call.SetInt("instanceIndex", pick.instanceIndex);
        call.SetInt("instanceWatermark", store.GetWatermark());
        return ToolResult::Complete;
    }
    const InstanceSource& source = store[pick.instanceIndex];

    call.SetBool("hit", true);
    call.SetInt("instanceIndex", pick.instanceIndex);
    call.SetInt("meshletIndex", pick.meshletIndex);
    call.SetInt("triangleId", pick.triangleIndex);
    call.SetFloat("viewDepth", pick.viewDepth);
    call.BeginArray("worldPos");
    for (int32_t i = 0; i < 3; ++i) { call.PushFloat(pick.worldPos[i]); }
    call.End();

    call.SetString("stableId", HexId(source.stableId).c_str());
    const entt::entity entity = FindEntity(state, StringID(source.stableId), registry);
    if (entity != entt::null) {
        const auto* name = registry.TryGet<Component::NameComponent>(entity);
        call.SetString("name", name ? name->name.c_str() : "");
        const auto* runtime = registry.TryGet<Component::MeshRuntime>(entity);
        const Assets::StaticModel* model = runtime ? registry.Assets().GetModel(runtime->modelHandle) : nullptr;
        if (model) { call.SetString("modelName", model->name.c_str()); } else { call.SetNull("modelName"); }
    }
    else {
        call.SetNull("name");
        call.SetNull("modelName");
    }

    call.SetInt("modelPrimitiveOrdinal", source.modelPrimitiveOrdinal);
    call.SetInt("primitiveIndex", source.primitiveIndex);
    call.SetInt("sourceNodeIndex", source.sourceNodeIndex);
    call.SetInt("modelSlot", source.modelSlot);
    call.SetString("materialId", HexId(source.materialID.id).c_str());
    call.SetInt("materialIndex", source.materialIndex);
    const Assets::Material* material = registry.Service<Engine::MaterialManager>().GetMaterial(source.materialID);
    if (material) {
        call.SetString("materialName", material->name.c_str());
        call.BeginArray("emissiveFactor");
        for (int32_t i = 0; i < 4; ++i) { call.PushFloat(material->props.emissiveFactor[i]); }
        call.End();
    }
    else {
        call.SetNull("materialName");
        call.SetNull("emissiveFactor");
    }
    call.SetBool("emissiveLight", source.emissiveMeshSlot != ~0u);
    call.SetInt("emissiveMeshSlot", source.emissiveMeshSlot);
    call.SetInt("lightIndex", source.lightIndex);
    return ToolResult::Complete;
}

static ToolResult RunPlay(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/run_play"};
    const char* name = call.GetString("name", "");
    if (!*name) {
        call.SetError("Missing name: a .wplay stem, its header name, or an absolute path");
        return ToolResult::Error;
    }
    if (state->playtest.bActive || !state->playtest.pendingPath.IsEmpty()) {
        call.SetError("A run is already active; poll get_engine_status.playtestActive until false");
        return ToolResult::Error;
    }

    const IAssetLoader::CachedPlayMetadata* found = nullptr;
    uint32_t matchCount = 0;
    bool bFoundCurrent = false;
    for (const auto& [id, meta] : registry.Assets().GetPlayCache()) {
        const Core::InlineString<128> stem{meta.source.Stem()};
        if (!(stem == name || meta.name == name || meta.source == name)) { continue; }
        const bool bCurrent = meta.sceneId == state->scene.currentSceneId;
        if (bCurrent && !bFoundCurrent) {
            found = &meta;
            matchCount = 1;
            bFoundCurrent = true;
        }
        else if (bCurrent == bFoundCurrent) {
            found = found ? found : &meta;
            ++matchCount;
        }
    }
    if (!found) {
        call.SetError("No .wplay with that stem, name, or path is in the scan; check query_assets");
        return ToolResult::Error;
    }
    if (matchCount > 1) {
        call.SetError(Core::InlineString<256>::Format("%u .wplay files match '%s'%s; pass the absolute path", matchCount, name,
                                                      bFoundCurrent ? " for the current scene" : "").c_str());
        return ToolResult::Error;
    }
    if (found->sceneId != state->scene.currentSceneId) {
        const auto* wanted = registry.Assets().GetSceneMetadata(found->sceneId);
        call.SetError(Core::InlineString<256>::Format("Run wants scene '%s' but '%s' is current", wanted ? wanted->sceneName.c_str() : "(unregistered)",
                                                      state->scene.currentSceneName.c_str()).c_str());
        return ToolResult::Error;
    }

    state->playtest.Arm(found->source.c_str());
    call.SetString("name", found->name.c_str());
    call.SetString("path", found->source.c_str());
    call.SetInt("eventCount", found->eventCount);
    return ToolResult::Complete;
}

static const char* InputContextName(const InputContext context)
{
    switch (context) {
        case InputContext::Editor: return "Editor";
        case InputContext::Menu: return "Menu";
        case InputContext::Gameplay: return "Gameplay";
        case InputContext::Console: return "Console";
        case InputContext::ProbeBake: return "ProbeBake";
    }
    return "Unknown";
}

static const char* RunModeName(const RunMode mode)
{
    switch (mode) {
        case RunMode::Edit: return "Edit";
        case RunMode::Simulate: return "Simulate";
        case RunMode::Play: return "Play";
    }
    return "Unknown";
}

static const char* AssetRelative(const Core::Path& path)
{
    const Core::Path assetRoot = Platform::GetAssetPath();
    const std::string_view root = assetRoot.View();
    const std::string_view full = path.View();
    if (full.size() > root.size() + 1 && full.substr(0, root.size()) == root && (full[root.size()] == '/' || full[root.size()] == '\\')) {
        return path.c_str() + root.size() + 1;
    }
    return path.c_str();
}

static const char* AssetGenerateStateName(const AssetGenerateState generateState)
{
    switch (generateState) {
        case AssetGenerateState::Queued: return "queued";
        case AssetGenerateState::Done: return "done";
        case AssetGenerateState::Failed: return "failed";
    }
    return "unknown";
}

static ToolResult GenerateAssets(EngineContext* ctx, EngineState*, Call& call)
{
    if (!ctx->requestAssetGenerateFn) {
        call.SetError("asset generation needs an editor build");
        return ToolResult::Error;
    }
    const uint32_t count = call.GetArraySize("paths");
    if (count == 0) {
        call.SetError("paths must be a non-empty array of source paths or \"missing\"");
        return ToolResult::Error;
    }
    Core::InlineVector<const char*, MAX_ASSET_GENERATE_RECORDS> paths;
    for (uint32_t i = 0; i < count && !paths.IsFull(); ++i) {
        paths.PushBack(call.GetArrayString("paths", i));
    }
    ctx->requestAssetGenerateFn(Core::Span<const char* const>(paths.Data(), paths.Size()), call.GetBool("regenerateTextures", false));

    call.BeginArray("queued");
    for (const AssetGenerateRecord& record : ctx->assetGenerateRecords) {
        if (record.rejectReason != nullptr) { continue; }
        call.PushObject();
        call.SetString("source", AssetRelative(record.source));
        call.SetString("kind", record.kind);
        call.SetString("output", AssetRelative(record.output));
        call.End();
    }
    call.End();
    call.BeginArray("rejected");
    for (const AssetGenerateRecord& record : ctx->assetGenerateRecords) {
        if (record.rejectReason == nullptr) { continue; }
        call.PushObject();
        call.SetString("source", AssetRelative(record.source));
        call.SetString("reason", record.rejectReason);
        call.End();
    }
    call.End();
    return ToolResult::Complete;
}

static ToolResult GetEngineStatus(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/get_engine_status"};
    const Core::TimeFrame t = ctx->publishedTimeFrame.Get();
    const int32_t quiet = state->assetLoad.quietFrames;

    call.SetFloat("gameFps", t.gameFps);
    call.SetFloat("renderFps", t.renderFps);
    call.SetBool("settled", quiet >= AssetLoadState::SETTLED_QUIET_FRAMES);
    call.SetInt("quietFrames", quiet);
    call.SetInt("settledThresholdFrames", AssetLoadState::SETTLED_QUIET_FRAMES);
    call.SetInt("loadingEntities", static_cast<int64_t>(CountLoadingEntities(state, registry)));
    call.SetBool("pendingAssetLoads", registry.Service<Engine::AssetManager>().HasPendingLoads());
    call.SetBool("assetGenerationPending", ctx->frameStatus.bAssetGenerationPending);
    call.BeginArray("assetGeneration");
    for (const AssetGenerateRecord& record : ctx->assetGenerateRecords) {
        if (record.rejectReason != nullptr) { continue; }
        call.PushObject();
        call.SetString("source", AssetRelative(record.source));
        call.SetString("state", AssetGenerateStateName(record.state));
        if (record.state != AssetGenerateState::Queued) { call.SetFloat("seconds", record.seconds); }
        call.End();
    }
    call.End();
    call.SetInt("pipelinesRegistered", ctx->pipelineManager->GetRegisteredPipelineCount());
    call.SetInt("pipelinesLoaded", ctx->pipelineManager->GetLoadedPipelineCount());
    call.SetBool("rescanResources", ctx->rescan.bResources);
    call.SetBool("screenshotInFlight", ctx->frameStatus.bScreenshotInFlight || state->requests.bWantsScreenshot || state->requests.screenshotBurstRemaining > 0);
    call.SetString("sceneId", HexId(state->scene.currentSceneId.id).c_str());
    call.SetString("sceneName", state->scene.currentSceneName.c_str());
    call.SetInt("stableEntityCount", static_cast<int64_t>(state->stableIdToEntityMap.Size()));
    call.SetString("inputContext", InputContextName(state->inputContext));
    call.SetString("runMode", RunModeName(state->runMode));
    call.SetFloat("runSeconds", IsRunning(state) ? state->timeFrame->totalTime - state->runStartTime : 0.0);
    call.SetBool("physicsEnabled", state->physics.bEnabled);
    const Physics::BodyCounts bodies = registry.Service<Physics::PhysicsWorld>().GetBodyCounts();
    call.BeginObject("physicsBodies");
    call.SetInt("total", bodies.total);
    call.SetInt("static", bodies.staticBodies);
    call.SetInt("kinematic", bodies.kinematic);
    call.SetInt("kinematicAwake", bodies.kinematicAwake);
    call.SetInt("dynamic", bodies.dynamic);
    call.SetInt("dynamicAwake", bodies.dynamicAwake);
    call.SetInt("dynamicAsleep", bodies.dynamic - bodies.dynamicAwake);
    call.End();
    call.BeginObject("stores");
    const InstanceStore& instanceStore = registry.Service<InstanceStore>();
    const ModelStore& modelStore = registry.Service<ModelStore>();
    const DeformStore& deformStore = registry.Service<DeformStore>();
    if (instanceStore.IsInitialized()) { call.SetInt("instancesUsed", instanceStore.GetStats().used); }
    if (modelStore.IsInitialized()) { call.SetInt("modelsUsed", modelStore.GetStats().used); }
    if (deformStore.IsInitialized()) {
        call.SetInt("deformSlotsUsed", deformStore.GetStats().used);
        call.SetInt("deformVerticesUsed", deformStore.GetVertexStats().used);
        call.SetInt("deformPendingFrees", deformStore.GetPendingFreeCount());
        call.SetInt("deformJobs", deformStore.GetFrameStats().jobs);
    }
    call.End();
    call.SetBool("playtestActive", state->playtest.bActive || !state->playtest.pendingPath.IsEmpty());
    call.SetString("playtestOutputDir", state->playtest.outputDir.c_str());
    return ToolResult::Complete;
}

static ToolResult SetRunMode(EngineContext* ctx, EngineState* state, Call& call)
{
    const char* mode = call.GetString("mode", "");
    const bool bEdit = strcmp(mode, "edit") == 0;
    const bool bSimulate = strcmp(mode, "simulate") == 0;
    const bool bPlay = strcmp(mode, "play") == 0;
    if (!bEdit && !bSimulate && !bPlay) {
        call.SetError("mode must be edit, simulate or play");
        return ToolResult::Error;
    }
    if (state->playtest.bActive || !state->playtest.pendingPath.IsEmpty()) {
        call.SetError("A .wplay run owns the run mode; poll get_engine_status.playtestActive until false");
        return ToolResult::Error;
    }
    if (!bEdit && !ctx->bGameLoaded) {
        call.SetError("game.dll is not loaded");
        return ToolResult::Error;
    }

    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/set_run_mode"};
    if (IsSimulating(state) && !bSimulate) { SimulateStop(ctx, state, registry); }
    if (IsPlaying(state) && !bPlay) { PlayStop(ctx, state, registry); }
    const bool bUseRuntimeScenes = call.GetBool("useRuntimeScenes", false);
    if (bSimulate && !IsSimulating(state)) { SimulateStart(ctx, state, registry, bUseRuntimeScenes); }
    if (bPlay && !IsPlaying(state)) { PlayStart(ctx, state, registry, bUseRuntimeScenes); }

    call.SetString("runMode", RunModeName(state->runMode));
    return ToolResult::Complete;
}

static bool ResolveComponent(EngineContext* ctx, EngineState* state, SystemRegistry& registry, Call& call, entt::entity& outEntity, const ComponentEntry*& outEntry, bool bAdd = false)
{
    uint64_t id = 0;
    if (!ParseHexId(call.GetString("stableId"), id)) {
        call.SetError("stableId must be 16 hex digits");
        return false;
    }
    outEntity = FindEntity(state, StringID(id), registry);
    if (outEntity == entt::null) {
        call.SetError("No live entity has that stable id");
        return false;
    }
    const char* name = call.GetString("component");
    const size_t* index = state->componentRegistry.registryMapping.Find(StringID(Hash(name, strlen(name))));
    outEntry = index ? &state->componentRegistry.registry[*index] : nullptr;
    if (!outEntry || !outEntry->has || !outEntry->serialize || !outEntry->restore) {
        call.SetError("Unknown or non-editable component type; names are the registered COMPONENT_NAME strings, e.g. TransformComponent");
        return false;
    }
    if (!outEntry->has(ctx, state, registry, outEntity)) {
        if (!bAdd || !outEntry->emplaceDefault || (outEntry->canAdd && !outEntry->canAdd(ctx, state, registry, outEntity))) {
            call.SetError(bAdd ? "The component cannot be added to that entity" : "The entity does not carry that component");
            return false;
        }
        outEntry->emplaceDefault(ctx, state, registry, outEntity);
    }
    return true;
}

static void SerializeComponent(EngineContext* ctx, EngineState* state, SystemRegistry& registry, const ComponentEntry& entry, entt::entity entity, Core::Vector<std::byte>& out)
{
    Core::TextWriter writer(out, true);
    entry.serialize(ctx, state, registry, entity, writer);
}

static void AppendLine(Core::Vector<std::byte>& out, std::string_view line)
{
    const auto* p = reinterpret_cast<const std::byte*>(line.data());
    out.Append(p, p + line.size());
    out.PushBack(std::byte{'\n'});
}

static void WriteComponentText(Call& call, Core::Vector<std::byte>& text)
{
    text.PushBack(std::byte{0});
    call.SetString("fields", reinterpret_cast<const char*>(text.Data()));
}

static ToolResult GetComponent(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/get_component"};
    entt::entity entity = entt::null;
    const ComponentEntry* entry = nullptr;
    if (!ResolveComponent(ctx, state, registry, call, entity, entry)) { return ToolResult::Error; }
    Core::Vector<std::byte> text(state->allocator, Core::AllocTag::EngineState);
    SerializeComponent(ctx, state, registry, *entry, entity, text);
    WriteComponentText(call, text);
    return ToolResult::Complete;
}

static ToolResult SetComponent(EngineContext* ctx, EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/set_component"};
    entt::entity entity = entt::null;
    const ComponentEntry* entry = nullptr;
    if (!ResolveComponent(ctx, state, registry, call, entity, entry, true)) { return ToolResult::Error; }

    const uint32_t fieldCount = call.GetArraySize("fields");
    if (fieldCount == 0) {
        call.SetError("fields must be a non-empty array of \"key|value\" lines");
        return ToolResult::Error;
    }
    Core::InlineVector<std::string_view, 64> keys;
    for (uint32_t i = 0; i < fieldCount && i < 64; ++i) {
        const std::string_view field = call.GetArrayString("fields", i);
        const std::string_view line = field.substr(0, field.find('\n'));
        const size_t bar = line.find('|');
        if (bar == 0 || line.empty() || line == ";") {
            call.SetError("Each field starts with one \"key|value\" line as the scene file writes it, floats as 0x hex bits; a list field continues with its records on further lines, a nested struct is its bare key line, its fields and a closing ;");
            return ToolResult::Error;
        }
        keys.PushBack(bar == std::string_view::npos ? line : line.substr(0, bar));
    }

    Core::Vector<std::byte> before(state->allocator, Core::AllocTag::EngineState);
    SerializeComponent(ctx, state, registry, *entry, entity, before);
    const std::string_view text(reinterpret_cast<const char*>(before.Data()), before.Size());

    Core::Vector<std::byte> patched(state->allocator, Core::AllocTag::EngineState);
    bool bUsed[64]{};
    int32_t depth = 0;
    size_t cursor = 0;
    // A replaced list field drops the records that followed it
    bool bSkipping = false;
    // A replaced nested struct drops its old block through the matching ;
    int32_t structSkip = 0;
    while (cursor < text.size()) {
        size_t lineEnd = text.find('\n', cursor);
        if (lineEnd == std::string_view::npos) { lineEnd = text.size(); }
        const std::string_view line = text.substr(cursor, lineEnd - cursor);
        cursor = lineEnd + 1;
        const size_t bar = line.find('|');
        if (structSkip > 0) {
            if (line == ";") { --structSkip; }
            else if (bar == std::string_view::npos) { ++structSkip; }
            continue;
        }
        if (bSkipping) {
            if (line == ";") {
                --depth;
                continue;
            }
            if (bar == std::string_view::npos) {
                ++depth;
                continue;
            }
            if (depth > 0) { continue; }
            bSkipping = false;
        }
        if (line == ";") { --depth; }
        else if (bar == std::string_view::npos) {
            bool bReplaced = false;
            for (uint32_t k = 0; depth == 0 && k < keys.Size(); ++k) {
                if (keys[k] != line) { continue; }
                AppendLine(patched, call.GetArrayString("fields", k));
                bUsed[k] = true;
                bReplaced = true;
                structSkip = 1;
                break;
            }
            if (bReplaced) { continue; }
            ++depth;
        }
        else if (depth == 0) {
            bool bReplaced = false;
            for (uint32_t k = 0; k < keys.Size(); ++k) {
                if (keys[k] != line.substr(0, bar)) { continue; }
                AppendLine(patched, call.GetArrayString("fields", k));
                bUsed[k] = true;
                bReplaced = true;
                bSkipping = true;
                break;
            }
            if (bReplaced) { continue; }
        }
        AppendLine(patched, line);
    }
    for (uint32_t k = 0; k < keys.Size(); ++k) {
        if (!bUsed[k]) { AppendLine(patched, call.GetArrayString("fields", k)); }
    }

    UndoStack& undo = state->editor.undo;
    undo.Begin(ctx, state, registry, entry->typeId, Core::Span<const entt::entity>(&entity, 1));
    entry->restore(ctx, state, registry, entity, Core::TextReader(patched.Data(), patched.Size()));
    undo.End(ctx, state, registry, entry->typeId);

    Core::Vector<std::byte> after(state->allocator, Core::AllocTag::EngineState);
    SerializeComponent(ctx, state, registry, *entry, entity, after);
    WriteComponentText(call, after);
    return ToolResult::Complete;
}

static constexpr uint32_t MAX_BATCH_CALLS = 8192;

static bool SubstituteBatchRefs(const std::string_view json, const Core::Vector<uint64_t>& ids, Core::Vector<char>& out)
{
    size_t i = 0;
    while (i < json.size()) {
        if (json[i] == '{' && i + 2 < json.size() && (json[i + 1] == '$' || json[i + 1] == '#') && json[i + 2] >= '0' && json[i + 2] <= '9') {
            size_t end = i + 2;
            uint64_t index = 0;
            while (end < json.size() && json[end] >= '0' && json[end] <= '9') {
                index = index * 10 + static_cast<uint64_t>(json[end] - '0');
                ++end;
            }
            if (end < json.size() && json[end] == '}') {
                if (index >= ids.Size() || ids[index] == 0) { return false; }
                const auto text = json[i + 1] == '$' ? HexId(ids[index]) : Core::InlineString<24>::Format("%llu", static_cast<unsigned long long>(ids[index]));
                out.Append(text.c_str(), text.c_str() + text.Size());
                i = end + 1;
                continue;
            }
        }
        out.PushBack(json[i]);
        ++i;
    }
    return true;
}

static ToolResult Batch(EngineContext* ctx, EngineState* state, Call& call)
{
    const Call::Impl& outer = *call.GetImpl();
    const JsonReader& reader = *outer.args;
    const JsonToken* calls = reader.Get(reader.Find(outer.argsToken, "calls"));
    if (!calls || calls->type != JsonType::Array || calls->childCount == 0) {
        call.SetError("calls must be a non-empty array of {tool, args}");
        return ToolResult::Error;
    }
    if (static_cast<uint32_t>(calls->childCount) > MAX_BATCH_CALLS) {
        call.SetError("calls holds more than 8192 entries; split the batch");
        return ToolResult::Error;
    }
    const bool bStopOnError = call.GetBool("stopOnError", true);

    Core::Vector<uint64_t> ids(state->allocator, Core::AllocTag::EngineState, calls->childCount);
    Core::Vector<char> argsText(state->allocator, Core::AllocTag::EngineState, 1024);
    JsonWriter argsJson(state->allocator, 1024);
    JsonReader argsReader(state->allocator);
    JsonReader resultReader(state->allocator);
    Core::Vector<char> resultText(state->allocator, Core::AllocTag::EngineState, 1024);
    uint32_t failed = 0;

    call.BeginArray("results");
    int32_t child = calls->firstChild;
    for (uint32_t index = 0; child >= 0; ++index, child = reader.Get(child)->next) {
        ids.PushBack(0);
        call.PushObject();
        const char* toolName = reader.GetString(reader.Find(child, "tool"), "");

        ToolEntry entry{};
        bool bFound = false;
        {
            ToolRegistry& r = state->mcpTools;
            std::lock_guard lock(r.mutex);
            if (const size_t* found = r.mapping.Find(StringID(Hash(toolName, strlen(toolName))))) {
                entry = r.tools[*found];
                bFound = true;
            }
        }

        const char* error = nullptr;
        if (!bFound || entry.invoke == &Batch) { error = "unknown tool, or a nested batch"; }

        Call::Impl inner(state->allocator);
        if (!error) {
            argsJson.Clear();
            argsText.Clear();
            const int32_t argsToken = reader.Find(child, "args");
            if (argsToken >= 0) { reader.Write(argsToken, argsJson); }
            else { argsJson.Raw("{}", 2); }
            if (!SubstituteBatchRefs(std::string_view(argsJson.Data(), argsJson.Size()), ids, argsText)) { error = "a {$N} or {#N} names an entry that returned no stableId"; }
            else if (!argsReader.Parse(argsText.Data(), argsText.Size())) { error = "args is not valid JSON"; }
        }

        if (!error) {
            inner.args = &argsReader;
            inner.argsToken = argsReader.Root();
            inner.result.BeginObject();
            Call innerCall(&inner);
            const ToolResult outcome = entry.invoke(ctx, state, innerCall);
            inner.result.End();
            if (outcome != ToolResult::Complete || inner.bError) { error = inner.bError ? inner.errorMessage.c_str() : "tool failed"; }
            else {
                resultText.Clear();
                resultText.Append(inner.result.Data(), inner.result.Data() + inner.result.Size());
                uint64_t id = 0;
                if (resultReader.Parse(resultText.Data(), resultText.Size()) && ParseHexId(resultReader.GetString(resultReader.Find(resultReader.Root(), "stableId"), ""), id)) {
                    ids.Back() = id;
                    call.SetString("stableId", HexId(id).c_str());
                }
            }
        }

        if (error) {
            ++failed;
            call.SetString("tool", toolName);
            call.SetString("error", error);
        }
        call.End();
        if (error && bStopOnError) { break; }
    }
    call.End();
    call.SetInt("failed", failed);
    return ToolResult::Complete;
}

void RegisterEngineTools(EngineState* state)
{
    RegisterTool(state, {
        .id = "batch"_sid,
        .name = "batch",
        .description = "Runs many tool calls in one engine frame, in order. Each entry is {tool, args}; inside any string, {$N} becomes the stableId entry N returned (16 hex digits) and {#N} the same id in decimal as scene file fields write it, so a spawn_entity and the set_component calls on what it spawned fit in one batch. Returns results[] with stableId per entry that returned one, and tool + error per failed entry; stops at the first error unless stopOnError is false.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "calls":{"type":"array","items":{"type":"object","properties":{"tool":{"type":"string"},"args":{"type":"object"}},"required":["tool"]}},
            "stopOnError":{"type":"boolean","default":true}},"required":["calls"]})",
        .invoke = &Batch,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "get_engine_status"_sid,
        .name = "get_engine_status",
        .description = "Readiness of the running scene: settled (no loads in flight for 30 frames), loading entity count, pending asset work, pipelines registered and loaded, current scene, input context, physics body counts (awake and asleep by motion type), GPU store usage (instances, model rows, deform slots and vertices, pending deform frees, last frame's deform jobs). Poll this after any mutation before trusting a screenshot or query.",
        .inputSchemaJson = nullptr,
        .invoke = &GetEngineStatus,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

#if WILL_EDITOR
    RegisterTool(state, {
        .id = "generate_assets"_sid,
        .name = "generate_assets",
        .description = "Generates engine assets from source files as the Asset Generation panel's Generate button does: .glb/.gltf to .wsmesh, standalone .png/.jpg to .wtexture, .hdr to .wenvmap, .ttf to .wsfont. Returns queued and rejected sources immediately; poll get_engine_status.assetGeneration until every entry is done or failed (failures are explained in engine.log). Finished outputs are rescanned automatically.",
        .inputSchemaJson = R"({"type":"object","required":["paths"],"properties":{
            "paths":{"type":"array","items":{"type":"string"},"description":"Source files, relative to the asset root or absolute. An explicit path always regenerates; \"missing\" adds every source with no output yet"},
            "regenerateTextures":{"type":"boolean","default":false,"description":"Also rebake a model's textures that already exist; missing ones are always made"}}})",
        .invoke = &GenerateAssets,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });
#endif

    RegisterTool(state, {
        .id = "run_play"_sid,
        .name = "run_play",
        .description = "Arms a .wplay run in the loaded scene, as the scene browser's Run button does. Returns immediately; poll get_engine_status.playtestActive until false, then read get_engine_status.playtestOutputDir for the captures.",
        .inputSchemaJson = R"({"type":"object","required":["name"],"properties":{
            "name":{"type":"string","description":"The .wplay file stem, its header name, or an absolute path; a stem or name prefers runs bound to the current scene"}}})",
        .invoke = &RunPlay,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

#if WILL_EDITOR
    RegisterTool(state, {
        .id = "set_run_mode"_sid,
        .name = "set_run_mode",
        .description = "Switches the editor between edit, simulate and play, as the toolbar's Play / Simulate / Stop buttons do; play captures the mouse like the Play button. Stopping restores the scene to its pre-run state. Returns the resulting runMode.",
        .inputSchemaJson = R"({"type":"object","required":["mode"],"properties":{
            "mode":{"type":"string","enum":["edit","simulate","play"]},
            "useRuntimeScenes":{"type":"boolean","description":"Start from saved runtime state; default false, ignores the toolbar"}}})",
        .invoke = &SetRunMode,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });
#endif

    RegisterTool(state, {
        .id = "get_camera"_sid,
        .name = "get_camera",
        .description = "The editor camera's world translation, rotation (w, x, y, z, the .wplay order), forward vector and vertical field of view. Use it to author .wplay camera paths from the current view.",
        .inputSchemaJson = nullptr,
        .invoke = &GetCamera,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "set_camera"_sid,
        .name = "set_camera",
        .description = "Moves the editor camera as a cut and returns the new pose. Omitted position components keep their current value. Aim with targetX/Y/Z (look at a world point, level horizon) or qw/qx/qy/qz; with neither, the rotation is kept. fovDegrees changes the editor camera's vertical field of view, which is a saved project setting.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},
            "targetX":{"type":"number"},"targetY":{"type":"number"},"targetZ":{"type":"number"},
            "qw":{"type":"number"},"qx":{"type":"number"},"qy":{"type":"number"},"qz":{"type":"number"},
            "fovDegrees":{"type":"number","minimum":5,"maximum":150}}})",
        .invoke = &SetCamera,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

#if WILL_EDITOR
    RegisterTool(state, {
        .id = "select_entities"_sid,
        .name = "select_entities",
        .description = "Replaces the editor selection with the entities whose stable ids are given, as clicking them in the outliner does. focus moves the editor camera back along its current view to frame them. Returns the ids selected and the ones not found.",
        .inputSchemaJson = R"({"type":"object","required":["ids"],"properties":{
            "ids":{"type":"array","items":{"type":"string"},"description":"16 hex digit stable ids, as find_entities returns; empty clears the selection"},
            "focus":{"type":"boolean","default":false},
            "distance":{"type":"number","default":6,"description":"Metres from the selection's centre when focusing"}}})",
        .invoke = &SelectEntities,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });
#endif

    RegisterTool(state, {
        .id = "delete_entities"_sid,
        .name = "delete_entities",
        .description = "Deletes the entities whose stable ids are given, with all their descendants, as the editor's Delete key does; the selection is cleared and the scene marked modified. Returns the ids deleted and the ones not found.",
        .inputSchemaJson = R"({"type":"object","required":["ids"],"properties":{
            "ids":{"type":"array","items":{"type":"string"},"description":"16 hex digit stable ids, as find_entities returns"}}})",
        .invoke = &DeleteEntities,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "raycast"_sid,
        .name = "raycast",
        .description = "Casts rays against the physics world. rays is a flat number list, six per ray: origin x, y, z then the ray vector x, y, z, whose length is the reach. Each hit gives the fraction along the ray, the world point, the surface normal and the body's entity stable id. ignoreLayers skips bodies on those object layers.",
        .inputSchemaJson = R"({"type":"object","required":["rays"],"properties":{
            "rays":{"type":"array","items":{"type":"number"},"description":"origin xyz, ray xyz per ray"},
            "ignoreLayers":{"type":"array","items":{"type":"integer"}}}})",
        .invoke = &Raycast,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "load_scene"_sid,
        .name = "load_scene",
        .description = "Unloads every loaded scene and loads one from disk by name or hex id; loading the current scene again reloads its file. A file written since the last scan needs the console command rescan first. Poll get_engine_status.settled afterwards, and never issue loads back to back.",
        .inputSchemaJson = R"({"type":"object","required":["name"],"properties":{
            "name":{"type":"string","description":"Scene name (the file stem) or its 16 hex digit id"},
            "discardChanges":{"type":"boolean","default":false,"description":"Proceed even if a loaded scene has unsaved edits, dropping them"}}})",
        .invoke = &LoadScene,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "get_deform_jobs"_sid,
        .name = "get_deform_jobs",
        .description = "The deform slots the last render frame re-deformed, each with its owning entity (skinned mesh or rope), deformer, drawn and picked LOD and vertex versions. Answers what is still deforming when nothing should be.",
        .inputSchemaJson = nullptr,
        .invoke = &GetDeformJobs,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

#if WILL_EDITOR
    RegisterTool(state, {
        .id = "save_scene"_sid,
        .name = "save_scene",
        .description = "Saves the current scene to its file as Ctrl+S does, with the editor's saved toast; all=true saves every modified scene and unsaved material as Ctrl+Shift+S does. Refused in play or simulate.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "all":{"type":"boolean","default":false,"description":"Save every modified scene and material, not just the current scene"}}})",
        .invoke = &SaveSceneTool,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });
#endif

    RegisterTool(state, {
        .id = "get_frame_timings"_sid,
        .name = "get_frame_timings",
        .description = "CPU and GPU frame timing for the running engine: frame counters, per-category GPU pass times in ms, culling counters, pipeline statistics, screenshotInFlight. Safe to poll.",
        .inputSchemaJson = nullptr,
        .invoke = &GetFrameTimings,
        .origin = Origin::Engine,
        .bNeedsDrain = false,
    });

    RegisterTool(state, {
        .id = "get_frame_cadence"_sid,
        .name = "get_frame_cadence",
        .description = "Per-frame cadence of the last game-to-render handoffs (up to 1024): wall interval between handoffs, content time each frame advanced, game ticks folded into each, game wait for a render slot, and editor/game camera movement and turn per frame, as distributions. vsyncGrid reports the fitted refresh and whether ticks advance by whole vsyncs (vsyncTicks; false means wall-time deltas). Joined with the present waiter: shownIntervalMs between consecutive shown frames, refreshMs (its median), missedFlips (intervals over 1.5x refresh) and missedRefreshes, tickToShownMs (tick start to shown), handoffToShownMs, tickToGpuDoneMs (tick start to the GPU finishing the frame) and gpuDoneToShownMs (time queued for display); the newest few handoffs are not shown yet. stagesMs splits tick start to shown into game (tick start to handoff), renderPickup (handoff to the render thread taking it), renderFence (waiting on the frame-in-flight fence), renderCpu (to the main submit), gpuQueue (submit to the GPU starting it), gpu (the main command buffer on the GPU), swapchainWait (waiting for the swapchain image plus the present blit) and present (GPU done to shown). Spread in contentDtMs or cameraMoveMm while moving at constant speed is visible judder. samples=true adds the raw rows.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "frames":{"type":"integer","default":512,"description":"Most recent handoffs to analyse, 2..1024"},
            "samples":{"type":"boolean","default":false,"description":"Include one row per frame"}}})",
        .invoke = &GetFrameCadence,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "get_log_info"_sid,
        .name = "get_log_info",
        .description = "Where the engine log file is and how to read it: path, flush policy, the frame-stamp format on every line, the MCP call-marker format, and the category names. The log is the return channel for side effects.",
        .inputSchemaJson = nullptr,
        .invoke = &GetLogInfo,
        .origin = Origin::Engine,
        .bNeedsDrain = false,
    });

    RegisterTool(state, {
        .id = "query_assets"_sid,
        .name = "query_assets",
        .description = "Lists the assets the engine knows about (models, skinned models, textures, cubemaps, fonts, scenes, prefabs) with ids, source paths, content versions and whether each is resident. Paginated.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "type":{"type":"string","enum":["model","skinned_model","texture","cubemap","font","scene","prefab"],"description":"Omit to list every type"},
            "nameContains":{"type":"string","description":"Case-insensitive substring filter on the asset name"},
            "limit":{"type":"integer","default":50,"minimum":1,"maximum":500},
            "offset":{"type":"integer","default":0,"minimum":0}}})",
        .invoke = &QueryAssets,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "query_scene"_sid,
        .name = "query_scene",
        .description = "Lists the live scene's entities by stable id with the names of the components each one carries. Paginated; filter by a component type name.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "withComponent":{"type":"string","description":"Only entities carrying this component type, e.g. NameComponent"},
            "includeComponents":{"type":"boolean","default":true},
            "limit":{"type":"integer","default":100,"minimum":1,"maximum":1000},
            "offset":{"type":"integer","default":0,"minimum":0}}})",
        .invoke = &QueryScene,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "get_component"_sid,
        .name = "get_component",
        .description = "One component's fields on a live entity, as the \"key|value\" lines the scene file writes (floats as 0x hex bits, blocks closed by ';'), defaults included.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "stableId":{"type":"string","description":"16 hex digits"},
            "component":{"type":"string","description":"Registered COMPONENT_NAME, e.g. TransformComponent"}},"required":["stableId","component"]})",
        .invoke = &GetComponent,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "set_component"_sid,
        .name = "set_component",
        .description = "Edits a live entity's component as the inspector would: adds the component first if the entity lacks it (not undoable, like Add Component), replaces the given top-level \"key|value\" lines, whole list fields or whole nested structs (same format get_component returns, floats as 0x hex bits), runs the component's edit-commit hook, marks the scene modified and records one undo step. Returns the fields after the edit.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "stableId":{"type":"string","description":"16 hex digits"},
            "component":{"type":"string","description":"Registered COMPONENT_NAME, e.g. TransformComponent"},
            "fields":{"type":"array","items":{"type":"string"},"description":"Lines like translation|0x3f800000|0x00000000|0x40000000. A list field is one entry holding its whole block as get_component prints it, e.g. \"materialOverrides|1\\nm\\nslot|0\\nid|123\\n;\", and replaces the list; a nested struct likewise, from its bare key line to its closing ;, e.g. \"profile\\ntype|1\\nwidth|0x40000000\\n;\""}},"required":["stableId","component","fields"]})",
        .invoke = &SetComponent,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });

#if WILL_EDITOR
    RegisterTool(state, {
        .id = "pick_pixel"_sid,
        .name = "pick_pixel",
        .description = "What is under a viewport pixel. With u and v (0..1, origin top-left of the image capture_screenshot saves) it arms a pick and returns {requestId, pending} immediately; the GPU answers a few frames later. Call it again with no arguments for the latest result: resolved, hit, and on a hit the instance slot, stable id, entity and model name, primitive, material and whether the instance is an emissive light.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "u":{"type":"number","minimum":0,"maximum":1,"description":"Horizontal position across the viewport image, 0 = left"},
            "v":{"type":"number","minimum":0,"maximum":1,"description":"Vertical position down the viewport image, 0 = top"}}})",
        .invoke = &PickPixel,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });
#endif

    RegisterTool(state, {
        .id = "capture_screenshot"_sid,
        .name = "capture_screenshot",
        .description = "Requests a PNG of the current viewport (editor UI included) and returns the path immediately. With frames > 1, captures that many consecutive render frames as <path stem>_000.png, _001.png, ... Files land over the following frames: poll get_engine_status.screenshotInFlight until false, then read them.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "path":{"type":"string","description":"Absolute output path; omit for <UserData>/screenshots/mcp_<frame>.png"},
            "frames":{"type":"integer","default":1,"minimum":1,"maximum":120,"description":"Consecutive render frames to capture"}}})",
        .invoke = &CaptureScreenshot,
        .origin = Origin::Engine,
        .bNeedsDrain = true,
    });
}
} // Engine::MCP
