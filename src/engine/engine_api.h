//
// Created by William on 2025-12-14.
//

#ifndef WILL_ENGINE_ENGINE_API_H
#define WILL_ENGINE_ENGINE_API_H


#include <chrono>
#include <entt/entt.hpp>
#include <imgui.h>
#include <ImGuizmo.h>

#include "clay/clay.h"
#include "core/containers/inline_vector.h"
#include "core/containers/map.h"
#include "core/containers/vector.h"
#include "core/math/random.h"
#include "core/types/math.h"
#include "engine/core/action_handle.h"
#include "engine/core/registry.h"
#include "assets/ids/environment_map_id.h"
#include "assets/ids/font_id.h"
#include "assets/ids/model_id.h"
#include "assets/ids/texture_id.h"
#include "render/interface/render_interface.h"
#include "physics/physics_config.h"
#include "engine/physics_layer_config.h"
#include "resources/scene/scene.h"
#include "engine/launch/launch_args.h"
#include "project_config.h"
#include "engine/input/input_frame.h"
#include "engine/input/action_state.h"
#include "engine/input/input_binding.h"
#include "core/containers/arena_fixed_map.h"
#include "engine/asset_manager.h"
#include "engine/builtin_assets.h"
#include "engine/component_registry.h"
#include "engine/systems/command_queue.h"
#include "engine/editor_state.h"
#include "engine/editor/probe_bake_system.h"
#include "engine/editor/shadow_bake_system.h"
#include "engine/editor/playtest_system.h"
#include "engine/console/console.h"
#include "engine/mcp/mcp_tool.h"
#include "engine/editor_texture_residency.h"
#include "engine/resources/model/instance_store.h"
#include "engine/resources/model/model_store.h"
#include "engine/resources/model/deform_store.h"
#include "engine/resources/light/analytic_light_store.h"
#include "engine/resources/light/tri_light_store.h"

namespace Engine
{
struct ResolvedCollisionEvent
{
    entt::entity e1{entt::null};
    entt::entity e2{entt::null};
    Vec3 worldNormal{};
    Vec3 contactPoint{};
    float penetrationDepth{0.0f};
    /** How fast the bodies were approaching along the normal at the contact point before the step resolved it, m/s; negative when separating. */
    float closingSpeed{0.0f};
};

struct PhysicsState
{
    float deltaTimeAccumulator = 0.0f;
    float interpolationAlpha = 0.0f;
    float timeScale = 1.0f;
    bool bEnabled = true;
    uint64_t stepCount = 0;
    Core::InlineVector<ResolvedCollisionEvent, Physics::MAX_COLLISION_EVENTS> resolvedAddedEvents;
    Core::InlineVector<ResolvedCollisionEvent, Physics::MAX_COLLISION_EVENTS> resolvedPersistedEvents;
    Core::InlineVector<ResolvedCollisionEvent, Physics::MAX_COLLISION_EVENTS> resolvedRemovedEvents;
    PhysicsLayerConfig layers{};
    bool bWarnedConveyorCap{false};
};

/** This frame's shadowed local lights and their views  */
struct LocalShadowSelection
{
    static constexpr const char* COMPONENT_NAME = "LocalShadowSelection";
    static constexpr uint32_t FREE_TILE = ~0u;

    Core::Array<Render::LocalShadowLight, LOCAL_SHADOW_MAX_VIEWS> lights{};
    uint32_t lightCount{0};
    Core::Array<ShadowViewGPU, LOCAL_SHADOW_MAX_VIEWS> views{};
    Core::Array<uint32_t, LOCAL_SHADOW_MAX_VIEWS> tileOwners{};
    Core::Array<LightInfo, LOCAL_SHADOW_MAX_VIEWS> tileLights{};
    uint32_t activeTiles{0};
    uint32_t dirtyTiles{0};
    glm::uvec2 atlasExtent{0};
    uint32_t resolution{0};
    uint32_t budget{0};
    uint32_t boundsChangeCount{0};
    bool bWasFrozen{false};
};

struct LightingState
{
    Render::LightingMode lightingMode{Render::LightingMode::Analytic};
    Render::GroundTruthMode groundTruthMode{Render::GroundTruthMode::None};
    bool bResetGroundTruth{false};
    int32_t groundTruthSpp{1};
    float groundTruthDofAperture{0.0f};
    float prevGroundTruthAperture{-1.0f};
    float prevGroundTruthFocus{-1.0f};

    Render::GTAOConfiguration gtaoConfig{};
    Render::AntiAliasingConfiguration aaConfig{};
    Render::PostProcessConfiguration postProcess{};
    Render::SIGMAParams sigmaParams{};
    Render::SunShadowMode sunShadowMode{Render::SunShadowMode::RayTraced};
    Render::CSMParams csm{};
    Render::LocalShadowParams localShadows{};

    Render::DDGIParams ddgi{};
    Render::ReflectionConfiguration reflection{};
    Render::ReflectionProbeConfiguration reflectionProbe{};
    float iblIntensity{1.0f};
    float indirectIntensity{1.0f};
    int32_t skyboxLOD{0};
};

enum class EmissiveDispatchState : uint8_t
{
    Live,
    EntityHidden,
    ProbeBakeHidden,
};

struct EmissiveDebugEntry
{
    entt::entity entity{entt::null};
    uint32_t instanceSlot{0};
    uint32_t firstLight{0};
    uint32_t triangleCount{0};
    uint32_t materialIndex{0};
    uint32_t modelSlot{0};
    glm::vec4 emissiveFactor{0.0f};
    Assets::MaterialID materialID{};
    EmissiveDispatchState dispatchState{EmissiveDispatchState::Live};
};

/** Counts are always current; entries only fill while bCapture is set. */
struct EmissiveDebugState
{
    static constexpr uint32_t MAX_ENTRIES = 4096;

    bool bCapture{false};
    /** Lit or not. */
    uint32_t reservedInstances{0};
    /** One per LOD0 meshlet of a reserved instance. */
    uint32_t meshletWatermark{0};
    uint32_t liveMeshes{0};
    uint32_t rebuiltMeshes{0};
    uint32_t rebuiltTriangles{0};
    uint32_t triLightWatermark{0};
    /** Zero when the feature is off. */
    uint32_t triLightCountFed{0};
    uint32_t analyticLightCount{0};
    bool bEntriesTruncated{false};
    Core::Vector<EmissiveDebugEntry> entries{};
};

struct DiagnosticsState
{
    bool bRadianceCache{false};
    bool bReGIR{false};
    bool bReGIRCursor{false};
    bool bWorldGridCursor{false};
    bool bEmissive{false};
    bool bStores{false};
    bool bPhysics{false};
};

struct PickPixelState
{
    float u{0.0f};
    float v{0.0f};
    uint32_t requestId{0};
    bool bPending{false};
    bool bPrintToConsole{false};

    uint32_t resolvedRequestId{0};
    bool bHit{false};
    uint32_t instanceIndex{~0u};
    uint32_t meshletIndex{~0u};
    uint32_t triangleIndex{~0u};
    float viewDepth{0.0f};
    glm::vec3 worldPos{0.0f};
};

struct CSMDebugState
{
    bool bDrawCascades{false};
    bool bFreeze{false};
    glm::vec3 frozenAnchor{0.0f};
};

struct LocalShadowDebugState
{
    bool bDrawViews{false};
    bool bRedrawnOnly{false};
    bool bFreeze{false};
    bool bDrawCasterChangeBodies{false};
};

struct ActivePostProcessVolume
{
    entt::entity entity{entt::null};
    int32_t priority{0};
    float weight{0.0f};
};

struct DebugState
{
    static constexpr uint32_t MAX_ACTIVE_POST_PROCESS_VOLUMES = 64;

    // Views
    Render::DebugRenderParams render{};
    Core::InlineString<> resourceName{};
    DebugTransformationType transformationType{};
    Render::DebugViewAspect viewAspect{};
    StringID shadingShaderOverride{};
    StringID lightingShaderOverride{};

    // Lighting
    bool bGIFreeze{false};
    Render::ReSTIRParams restir{};
    EmissiveDebugState emissive{};
    CSMDebugState csm{};
    LocalShadowDebugState localShadow{};
    Render::ViewData cullFreezeView{};
    Core::InlineString<80> hudMemoryText{"Mem: ..."};
    float hudMemoryRefreshTimer{1.0f};
    bool bProbePreview{false};
    bool bProbePreviewIrradiance{false};
    float probePreviewRoughness{0.0f};
    Core::InlineVector<ActivePostProcessVolume, MAX_ACTIVE_POST_PROCESS_VOLUMES> postProcessVolumes{};

    // Tools
    bool bEnableUI{false};
    bool bVerifyStoresOnce{false};
    DiagnosticsState diagnostics{};
    PickPixelState pick{};
    int32_t profileCameraSlot{-1};
    bool bDebugCamera{false};

    // Frame pacing
    float pacingLeadOverrideMs{0.0f};
    uint32_t pacingIntervalOverride{0};
    float pacingStallMs{0.0f};

    void SetView(const char* name, DebugTransformationType transform, Render::DebugViewAspect aspect)
    {
        resourceName = Core::InlineString(name);
        transformationType = transform;
        viewAspect = aspect;
        render.materialView = Render::MaterialViewMode::Lit;
    }

    void SetMaterialView(Render::MaterialViewMode mode)
    {
        render.materialView = mode;
        if (mode != Render::MaterialViewMode::Lit) { resourceName.Clear(); }
    }
};

struct DDGIConvergeBoost
{
    bool bActive{false};
    int32_t frame{0};
    float stashedHysteresis{0.0f};
    float stashedVisibilityHysteresis{0.0f};
    uint32_t stashedRaysPerProbe{0};
    uint32_t stashedOuterRaysPerProbe{0};
    uint32_t stashedRadianceCacheShadeInterval{0};
    uint32_t stashedRadianceCacheAccumCap{0};
};

enum class WindowModeRequest : uint8_t
{
    None,
    Toggle,
    Windowed,
    Borderless,
};

struct FrameRequests
{
    static constexpr const char* COMPONENT_NAME = "FrameRequests";

    bool bWantsScreenshot{false};
    /** Empty means the renderer picks a timestamped name under the user screenshots folder. */
    Core::InlineString<512> screenshotPath{};
    /** Consecutive render frames still to capture */
    int32_t screenshotBurstRemaining{0};
    int32_t screenshotBurstIndex{0};
    Core::InlineString<512> screenshotBurstBase{};
    bool bViewportClickPending{false};
    bool bRequestedQuit{false};

    WindowModeRequest windowMode{WindowModeRequest::None};
    int32_t windowDisplay{-1};
    bool bLogDisplays{false};

    bool bLogRDG{false};
    /** One shot: the next dirty pass teleports kinematic bodies instead of sweeping them. */
    bool bTeleportPhysics{false};
    Render::RenderReset renderReset{Render::RenderReset::None};

    void RequestRenderReset(Render::RenderReset reset)
    {
        if (reset > renderReset) { renderReset = reset; }
    }
};

struct AssetLoadState
{
    static constexpr int32_t SETTLED_QUIET_FRAMES = 30;

    Core::InlineVector<Assets::ModelID, 256> pendingHotReloadModelIds{};
    Core::InlineVector<Assets::FontID, 256> pendingHotReloadFontIds{};
    Core::InlineVector<Assets::TextureID, 256> pendingHotReloadTextureIds{};
    Core::InlineVector<Assets::EnvironmentMapID, 256> pendingHotReloadEnvironmentMapIds{};

    int32_t pendingModelWaitCount{0};
    std::chrono::steady_clock::time_point modelWaitLastActivity{};

    int32_t pendingProceduralWaitCount{0};
    std::chrono::steady_clock::time_point proceduralWaitLastActivity{};

    /** Consecutive frames with no asset or entity load in flight. */
    int32_t quietFrames{0};
};

struct SceneState
{
    static constexpr const char* COMPONENT_NAME = "SceneState";

    StringID currentSceneId{0};
    Core::InlineString<128> currentSceneName{};
    StringID currentCheckpointId{};
    int32_t currentCheckpointPriority{INT32_MIN};
    int32_t newEntityNameTally{0};
};

enum class RunMode : uint8_t { Edit, Simulate, Play };

struct EngineState
{
    EngineState() = default;

    EngineState(Core::TlsfAllocator* allocator, Core::VirtualMemoryManager* virtualMemory);

    ~EngineState() = default;

    InputContext inputContext{InputContext::Editor};
    RunMode runMode{RunMode::Edit};
    /** timeFrame->totalTime when the current Play or Simulate session started. */
    float runStartTime{0.0f};
    /** A mid-run scene switch restarts the same way. */
    bool bRunUsesRuntimeScenes{false};
    FrameRequests requests{};

    const Core::TimeFrame* timeFrame{nullptr};

    /** The allocator this state was constructed with */
    Core::TlsfAllocator* allocator{nullptr};

    /**
     * Accumulated across game ticks since the last render-prepare; drained and reset each render frame.
     * Note: Do not use directly, timeFrame will be replaced with this in the render frame function.
     */
    Core::TimeFrame renderTimeFrame{};

    CommandQueue commandQueue{};
    Registry registry;
    Core::Map<StringID, entt::entity> stableIdToEntityMap;
    bool bHierarchyOrderDirty{true};
    /** Dynamic bodies whose render pose still interpolates, and their descendants, parents first. Rebuilt by ResolveWorldTransforms each game frame. */
    Core::Vector<entt::entity> physicsDrivenTransforms{};
    ComponentRegistry componentRegistry{};
    MCP::ToolRegistry mcpTools{};
    Clay_Arena clayArena{};
    // todo: remove
    Assets::FontHandle uiFont{Assets::FontHandle::INVALID};
    const IAssetLoader* uiFontLoader{nullptr};

private:
    InstanceStore instanceStore{};
    ModelStore modelStore{};
    DeformStore deformStore{};
    AnalyticLightStore analyticLightStore{};
    LocalShadowSelection localShadowSelection{};
    TriLightStore triLightStore{};

public:
    AssetLoadState assetLoad{};
    BuiltinAssets builtinAssets{};

    // Engine Features
    InputState input;
    entt::entity renderedCamera{entt::null};

    // Gameplay
    SceneState scene{};
    Render::ScreenFadeState screenFade{};

    PhysicsState physics;
    LightingState lighting;
    EditorState editor;
    DebugState debug;
    DDGIConvergeBoost ddgiConvergeBoost;
    ProbeBakeSystem probeBake{};
    ShadowBakeSystem shadowBake{};
    PlaytestSystem playtest{};
    CameraRecorder cameraRecorder{};
    Console::ConsoleState console{};
    ProjectConfig projectConfig{};
    Args::LaunchArgs* launchArgs{nullptr};

    friend class WillEngine;
};

class EngineAPI
{};
} // Engine

#endif //WILL_ENGINE_ENGINE_API_H
