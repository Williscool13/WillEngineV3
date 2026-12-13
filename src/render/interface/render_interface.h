//
// Created by William on 2025-12-12.
//

#ifndef WILL_ENGINE_RENDER_INTERFACE_H
#define WILL_ENGINE_RENDER_INTERFACE_H

#include <glm/glm.hpp>
#include <glm/detail/type_quat.hpp>

#include "core/string_id.h"
#include "core/memory/dirty_bits.h"
#include "core/containers/arena_fixed_map.h"
#include "core/containers/arena_fixed_vector.h"
#include "core/containers/arena_map.h"
#include "core/containers/arena_vector.h"
#include "core/containers/vector.h"
#include "core/memory/virtual_arena.h"
#include "core/time/time_frame.h"
#include "core/types/transform.h"
#include "core/types/access_parts.h"
#include "core/types/debug_line.h"
#include "render/interface/material_id.h"
#include "render/interface/render_material.h"
#include "render/interface/text_material_id.h"
#include "core/containers/inline_vector.h"
#include "core/containers/array.h"
#include "render/shaders/lights_interop.h"
#include "render/shaders/model_interop.h"
#include "render/shaders/push_constant_interop.h"
#include "render/interface/render_params.h"
#include "render/shaders/reflection_probe_interop.h"
#include "render/shaders/text_interop.h"


namespace Render
{
class RenderThread;
}

namespace Render
{
constexpr uint32_t FRAME_BUFFER_COUNT = 3;

struct ViewData
{
    float fovRadians;
    float aspectRatio;
    float nearPlane;
    glm::vec3 cameraPos;
    glm::vec3 cameraLookAt;
    glm::vec3 cameraForward;
    glm::vec3 cameraUp;

    glm::mat4 view;
    glm::mat4 proj;
};

enum class DebugViewAspect
{
    None,
    Depth,
    Stencil
};

struct RenderView
{
    static constexpr const char* COMPONENT_NAME = "RenderView";

    ViewData currentViewData;
    ViewData previousViewData;

    // render target color
    // render target depth
};

struct DirectionalLight
{
    glm::vec3 direction{0.577f, -0.577f, 0.577f};
    float intensity{2.0f};
    glm::vec3 color{1.0f, 1.0f, 1.0f};
    float angularRadiusDegrees{1.0f}; // sun-disk half-angle; 0 = hard shadows
    float volumetricScale{1.0f};
    bool bEnabled{false};
};

struct VolumetricFog
{
    glm::vec3 albedo{1.0f, 1.0f, 1.0f};
    float density{0.005f}; // extinction per metre at baseHeight
    float heightFalloff{0.1f}; // per metre above baseHeight
    float baseHeight{0.0f};
    float anisotropy{0.2f};
    float ambientScale{1.0f};
    float maxDistance{128.0f};
    bool bEnabled{false};
};

struct Sprite
{
    glm::vec3 worldPosition{0.0f};
    float pixelSize{24.0f};
    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    uint64_t stableId{0};
    uint32_t textureIndex{0};
    uint32_t samplerIndex{0};
    bool billboard{true};
};

struct SpriteBatch
{
    uint32_t offset;
    uint32_t count;
    uint32_t textureIndex;
    uint32_t samplerIndex;
};

enum class ScreenFadeMode : uint8_t
{
    None = 0,
    Fade,
    Iris,
    Wipe,
    Dissolve,
    Letterbox,
};

struct ScreenFadeState
{
    ScreenFadeMode mode{ScreenFadeMode::None};
    /** 0 = scene visible, 1 = fully covered. */
    float progress{0.0f};
    float softness{0.03f};
    glm::vec2 center{0.5f, 0.5f};
    glm::vec2 direction{1.0f, 0.0f};
    glm::vec3 color{0.0f, 0.0f, 0.0f};
    bool bDrawOverUI{false};
};

/**
 * 1 Unit of rendering for the renderer. Represents 1 primitive for a mesh (multiple primitives can share the same model matrix, hence the modelIndex).
 * Slot-indexed by stable InstanceStore index; a default-constructed entry is a dead slot.
 */
struct PrimitiveInstanceData
{
    uint32_t primitiveIndex{DEAD_SLOT_PRIMITIVE_INDEX};
    Render::MaterialID materialID{};
    uint32_t materialIndex{0};
    uint32_t modelIndex{};
    uint64_t stableId{};
    uint64_t blasDeviceAddress{};
    uint32_t lightIndex{0xFFFFFFFFu};
    uint32_t emissiveTriLightBase{0xFFFFFFFFu};
    bool ddgiVisible{true};
    bool motionBlur{true};
    bool alphaCutout{true};
};

struct ActiveMaterial
{
    uint32_t materialSlot{};
    RenderMaterial material{};
};

struct CustomShaderDraw
{
    Core::InlineString<> prefix;
    StringID pipelineId;

    Core::Array<uint32_t, 38> pushConstantCustomData;
    /**
     * Allocated when added to custom draw map in ViewFamily
     */
    Core::Vector<PrimitiveInstanceData> primitiveInstances;

    int32_t stencilValue{-1}; // if >=0 will be set with dynamic state

    // Transient data read/written by the render thread during render graph construction
    uint32_t instanceBufferOffset{0};
};

struct DebugBox
{
    glm::vec3 center;
    glm::vec3 extents;
    glm::quat rotation;
    glm::vec4 color{0.0f, 1.0f, 0.0f, 1.0f};
    float width{0.05f};
    uint64_t stableId{0};
};

struct DebugSphere
{
    glm::vec3 center;
    float radius;
    glm::vec4 color{0.0f, 1.0f, 0.0f, 1.0f};
    float width{0.05f};
    uint64_t stableId{0};
};

struct DebugSolidSphere
{
    glm::vec3 center;
    float radius;
    glm::vec4 color{0.0f, 1.0f, 0.0f, 0.2f};
};

struct DebugSolidBox
{
    glm::vec3 center;
    glm::vec3 extents;
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 color{0.0f, 1.0f, 0.0f, 0.2f};
};

struct DebugRect
{
    glm::vec3 center;
    float halfX;
    float halfY;
    glm::vec3 axisX;
    glm::vec3 axisY;
    glm::vec4 color{0.0f, 1.0f, 0.0f, 1.0f};
    float width{0.05f};
    uint64_t stableId{0};
};

struct DebugArrow
{
    glm::vec3 start;
    glm::vec3 end;
    float headSize{0.15f};
    float shaftWidth{0.03f};
    glm::vec4 color{1.0f, 1.0f, 0.0f, 1.0f};
    float width{0.03f};
    uint64_t stableId{0};
};

/** Axis = local Y. `halfHeight` excludes the hemispherical caps. */
struct DebugCapsule
{
    glm::vec3 center;
    float radius;
    float halfHeight;
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 color{0.0f, 1.0f, 0.0f, 1.0f};
    float width{0.05f};
    uint64_t stableId{0};
};

/** Axis = local Y. `halfHeight` is half the total height. */
struct DebugCylinder
{
    glm::vec3 center;
    float radius;
    float halfHeight;
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 color{0.0f, 1.0f, 0.0f, 1.0f};
    float width{0.05f};
    uint64_t stableId{0};
};

#ifdef WDEBUG
#define DEBUG_ADD_BOX(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_SPHERE(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_RECT(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_ARROW(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_CAPSULE(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_CYLINDER(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_SOLID_SPHERE(container, ...) container.PushBack(__VA_ARGS__)
#define DEBUG_ADD_SOLID_BOX(container, ...) container.PushBack(__VA_ARGS__)
#else
#define DEBUG_ADD_BOX(container, ...) ((void)0)
#define DEBUG_ADD_SPHERE(container, ...) ((void)0)
#define DEBUG_ADD_RECT(container, ...) ((void)0)
#define DEBUG_ADD_ARROW(container, ...) ((void)0)
#define DEBUG_ADD_CAPSULE(container, ...) ((void)0)
#define DEBUG_ADD_CYLINDER(container, ...) ((void)0)
#define DEBUG_ADD_SOLID_SPHERE(container, ...) ((void)0)
#define DEBUG_ADD_SOLID_BOX(container, ...) ((void)0)
#endif


struct ImageAcquireOperation
{
    uint64_t image;
    uint32_t aspectMask;
    uint32_t baseMipLevel;
    uint32_t levelCount;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
    uint64_t srcStageMask;
    uint64_t srcAccessMask;
    uint32_t oldLayout;
    uint64_t dstStageMask;
    uint64_t dstAccessMask;
    uint32_t newLayout;
    uint32_t srcQueueFamilyIndex;
    uint32_t dstQueueFamilyIndex;
};

struct SwapchainRecreateCommand
{
    bool bEngineCommandsRecreate{};
    uint32_t windowWidth{0};
    uint32_t windowHeight{0};
    bool bIsMinimized{false};
    bool bVsync{true};
};

struct ViewportResizeCommand
{
    bool bEngineCommandsResize{false};
    uint32_t sizeX{0};
    uint32_t sizeY{0};
};

struct ViewportRect
{
    uint32_t offsetX{0};
    uint32_t offsetY{0};
    uint32_t sizeX{0};
    uint32_t sizeY{0};
};

struct TextDrawCall
{
    uint32_t quadOffset;
    uint32_t quadCount;
    uint32_t fontCurveByteOffset;
    uint32_t textMaterialIndex;
    uint32_t fontAtlasIndex;
    uint32_t sdfGridDims;
};

struct TextInstanceDataFull
{
    uint32_t modelIndex{0};
    uint32_t modelFlags{0};
    uint32_t fontCurveByteOffset{0};
    uint32_t textMaterialIndex{0};
    uint32_t fontAtlasIndex{0};
    uint32_t sdfGridDims{0};
    uint64_t stableId{0};
};

struct UITextDrawCall
{
    uint32_t quadOffset;
    uint32_t quadCount;
    uint32_t fontCurveByteOffset;
    int32_t zIndex;
};

struct UIRenderCommandImage
{
    Vec2 pxMin;
    Vec2 pxMax;
    Vec2 uvMin;
    Vec2 uvMax;
    Vec4 tintColor;
    Vec4 cornerRadius; // x=TL, y=TR, z=BL, w=BR in pixels
    uint32_t imageBindlessIndex;
    int16_t zIndex;
};

struct UIRectDrawCall
{
    float4 color;
    float4 cornerRadius; // x=TL, y=TR, z=BL, w=BR in pixels
    float2 pxMin;
    float2 pxMax;
    int32_t zIndex;
};

struct UIScissorCommand
{
    int32_t x, y;
    uint32_t width, height;
};

struct UIOverlayColorCommand
{
    float4 color;
};

struct UIBorderDrawCall
{
    float4 color;
    float4 borderWidths; // x=left, y=right, z=top, w=bottom in pixels
    float4 cornerRadius; // x=TL, y=TR, z=BL, w=BR in pixels
    float2 pxMin; // pixel-space bounds (Clay coords, y=0 at top)
    float2 pxMax;
    int32_t zIndex;
};

enum class UICommandType : uint8_t { Rect, Image, Text, Border, ScissorPush, ScissorPop, OverlayPush, OverlayPop };

struct UIDrawCommand
{
    UICommandType type;

    union
    {
        UIScissorCommand scissor;
        UIOverlayColorCommand overlay;
        UIRectDrawCall rect;
        UIRenderCommandImage image;
        UITextDrawCall text;
        UIBorderDrawCall border;
    };
};


struct ViewFamilyWatermarks
{
    size_t instancePayload{128};
    size_t instanceRuns{64};
    size_t worldGlyphQuads{256};
    size_t textInstances{32};
    size_t modelPayload{256};
    size_t modelRuns{64};
    size_t modelDynamicPayload{256};
    size_t modelDynamicRows{256};
    size_t deformPayload{16};
    size_t deformRuns{16};
    size_t deformPoses{256};
    size_t deformJobs{16};
    size_t deformBlasBuilds{16};
    size_t lightPayload{256};
    size_t lightRuns{64};
    size_t materialPayload{64};
    size_t materialRuns{16};
    size_t activeMaterials{256};
    size_t activeTextMaterials{32};
    size_t textMaterials{256};
    size_t debugLines{256};
    size_t debugBoxes{256};
    size_t debugSpheres{256};
    size_t debugRects{256};
    size_t debugArrows{256};
    size_t debugCapsules{256};
    size_t debugCylinders{256};
    size_t debugSolidSpheres{64};
    size_t debugSolidBoxes{64};
    size_t uiDrawCommands{64};
    size_t uiGlyphQuads{512};
    size_t textDrawCalls{256};
    size_t sprites{256};
    size_t spriteBatches{16};
};

struct ProbePreviewSphere
{
    uint32_t cubemapIndex{0};
    glm::vec3 position{0.0f};
    float radianceScale{1.0f};
};

struct ProbePreviewSettings
{
    bool bActive{false};
    bool bIrradiance{false};
    float roughness{0.0f};
    float radius{0.5f};
};

inline constexpr size_t MAX_LOCAL_DDGI_VOLUMES = 64;
inline constexpr int32_t LOCAL_DDGI_PROBES_PER_AXIS = 10;

struct LocalDDGIVolume
{
    glm::vec3 corner{0.0f};
    float probeSpacing{0.5f};
    uint64_t volumeId{0};
};

struct LocalShadowLight
{
    uint32_t lightIndex{0};
    // Faces present, +X -X +Y -Y +Z -Z. Bit 0 alone for a spot
    uint32_t faceMask{0};
    // Atlas tile per face, LOCAL_SHADOW_TILE_BITS each
    uint32_t faceTiles{0};
    float strength{1.0f};
    bool bOverlay{false};
};

inline constexpr uint32_t MAX_BAKED_SHADOW_LIGHTS = 256;
inline constexpr uint32_t MAX_BOUNDS_CHANGES = 10000;

struct BakedShadowLight
{
    uint32_t lightIndex{0};
    uint32_t textureArrayIndex{0};
    bool bMovingObjectShadows{true};
};

struct ViewFamilyRenderables
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyRenderables";

    uint32_t instanceCount{0};
    Core::ArenaVector<Instance> instancePayload{};
    Core::ArenaVector<Core::DirtyRun> instanceRuns{};

    uint32_t modelCount{0};
    Core::ArenaVector<Model> modelPayload{};
    Core::ArenaVector<Core::DirtyRun> modelRuns{};
    Core::ArenaVector<Model> modelDynamicPayload{};
    Core::ArenaVector<uint32_t> modelDynamicRows{};

    uint32_t deformCount{0};
    Core::ArenaVector<DeformedGeometry> deformPayload{};
    Core::ArenaVector<Core::DirtyRun> deformRuns{};
    Core::ArenaVector<DeformJoint> deformPoses{};
    Core::ArenaVector<DeformJob> deformJobs{};
    Core::ArenaVector<DeformBlasBuild> deformBlasBuilds{};

    uint32_t materialCount{0};
    Core::ArenaVector<MaterialProperties> materialPayload{};
    Core::ArenaVector<Core::DirtyRun> materialRuns{};

    Core::ArenaVector<ActiveMaterial> activeMaterials{};
};

struct ViewFamilyText
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyText";

    Core::ArenaVector<WorldGlyphQuad> worldGlyphQuads{};
    Core::ArenaVector<TextInstanceDataFull> textInstances{};
    /** Indexes into text materials vector */
    Core::ArenaMap<Render::TextMaterialID, uint32_t> activeTextMaterials{};
    Core::ArenaVector<TextRenderMaterial> textMaterials{};
    Core::ArenaVector<TextDrawCall> textDrawCalls{};
};

struct ViewFamilySprites
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilySprites";

    Core::ArenaVector<Sprite> sprites{};
    Core::ArenaVector<SpriteBatch> spriteBatches{};
};

struct ViewFamilyFog
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyFog";

    VolumetricFog volumetricFog{};
    /** Camera-culled local fog volumes, nearest first. */
    Core::InlineVector<FogVolumeGPU, VOLUMETRIC_FOG_MAX_VOLUMES> fogVolumes{};
};

struct ViewFamilyLights
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyLights";

    DirectionalLight directionalLight{};
    uint32_t analyticLightCount{0};
    /** Only the analytic slots that changed, concatenated in lightRuns order. */
    Core::ArenaVector<LightInfo> lightPayload{};
    Core::ArenaVector<Core::DirtyRun> lightRuns{};
    uint32_t triLightCount{0};

    /** Meshlet and mesh watermarks of the TriLightStore; LightData reads meshlets/meshes below them. */
    uint32_t emissiveMeshletCount{0};
    uint32_t emissiveMeshCount{0};
    Core::ArenaFixedVector<EmissiveTriLightWork> emissiveTriWork{};

    uint32_t localShadowLightCount{0};
    Core::Array<LocalShadowLight, LOCAL_SHADOW_MAX_VIEWS> localShadowLights{};
    // Indexed by atlas tile
    Core::Array<ShadowViewGPU, LOCAL_SHADOW_MAX_VIEWS> localShadowViews{};
    uint32_t localShadowActiveTiles{0};
    uint32_t localShadowDirtyTiles{0};
    glm::uvec2 localShadowAtlasExtent{0};
    Core::ArenaFixedVector<glm::vec4> boundsChanges{};
    bool bBoundsChangesOverflow{false};
};

struct ViewFamilyBakedShadows
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyBakedShadows";

    Core::InlineVector<BakedShadowLight, MAX_BAKED_SHADOW_LIGHTS> bakedShadowLights{};
};

struct ViewFamilyProbes
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyProbes";

    Core::ArenaFixedVector<ReflectionProbeGPU> reflectionProbes{};
    ProbePreviewSettings probePreviewSettings{};
    Core::ArenaFixedVector<ProbePreviewSphere> probePreviews{};
    bool bReflectionProbeBruteForce{false};
};

struct ViewFamilyDDGIVolumes
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyDDGIVolumes";

    Core::ArenaFixedVector<LocalDDGIVolume> localDDGIVolumes{};
};

/** Includes post process settings; volume overrides reach any of it by field name. */
struct ViewFamilySettings
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilySettings";

    int32_t skyboxIndex{-1};
    int32_t skyboxLOD{0};

    GTAOConfiguration gtaoConfig{};
    AntiAliasingConfiguration aaConfig{};
    PostProcessConfiguration postProcessConfig{};
    ScreenFadeState screenFade{};
    SIGMAParams sigmaParams{};
    SunShadowMode sunShadowMode{SunShadowMode::RayTraced};
    CSMParams csm{};
    glm::vec3 csmAnchor{0.0f};
    ViewData cullFreezeView{};
    LocalShadowParams localShadows{};
    float iblIntensity{1.0f};
    float indirectIntensity{1.0f};
    float resolutionScale{1.0f};

    // Debugging
    Core::InlineString<> debugResourceName{};
    DebugTransformationType debugTransformationType{};
    DebugViewAspect debugViewAspect{};

    // Lighting
    LightingMode lightingMode{LightingMode::Analytic};
    GroundTruthMode groundTruthMode{GroundTruthMode::None};
    bool bResetGroundTruth{false};
    uint32_t groundTruthSpp{1};
    float groundTruthDofAperture{0.0f};
    StringID shadingShaderOverride{};
    StringID lightingShaderOverride{};
};

struct ViewFamilyDebugDraws
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyDebugDraws";

    Core::ArenaVector<Core::DebugLine> debugLines{};
    Core::ArenaVector<DebugBox> debugBoxes{};
    Core::ArenaVector<DebugSphere> debugSpheres{};
    Core::ArenaVector<DebugRect> debugRects{};
    Core::ArenaVector<DebugArrow> debugArrows{};
    Core::ArenaVector<DebugCapsule> debugCapsules{};
    Core::ArenaVector<DebugCylinder> debugCylinders{};
    Core::ArenaVector<DebugSolidSphere> debugSolidSpheres{};
    Core::ArenaVector<DebugSolidBox> debugSolidBoxes{};

    struct Mark
    {
        size_t lines, boxes, spheres, rects, arrows, capsules, cylinders;
    };

    [[nodiscard]] Mark GetMark() const
    {
        return {debugLines.Size(), debugBoxes.Size(), debugSpheres.Size(), debugRects.Size(), debugArrows.Size(), debugCapsules.Size(), debugCylinders.Size()};
    }

    /** Gives every primitive added since `mark` this owner, so clicking it selects the owner. */
    void StampSince(const Mark& mark, uint64_t stableId)
    {
        for (size_t i = mark.lines; i < debugLines.Size(); ++i) { debugLines[i].stableId = stableId; }
        for (size_t i = mark.boxes; i < debugBoxes.Size(); ++i) { debugBoxes[i].stableId = stableId; }
        for (size_t i = mark.spheres; i < debugSpheres.Size(); ++i) { debugSpheres[i].stableId = stableId; }
        for (size_t i = mark.rects; i < debugRects.Size(); ++i) { debugRects[i].stableId = stableId; }
        for (size_t i = mark.arrows; i < debugArrows.Size(); ++i) { debugArrows[i].stableId = stableId; }
        for (size_t i = mark.capsules; i < debugCapsules.Size(); ++i) { debugCapsules[i].stableId = stableId; }
        for (size_t i = mark.cylinders; i < debugCylinders.Size(); ++i) { debugCylinders[i].stableId = stableId; }
    }
};

/** Stamps everything drawn during its lifetime with one owner. */
struct DebugDrawOwnerScope
{
    DebugDrawOwnerScope(ViewFamilyDebugDraws& draws_, uint64_t stableId_) : draws(draws_), mark(draws_.GetMark()), stableId(stableId_) {}
    ~DebugDrawOwnerScope() { draws.StampSince(mark, stableId); }
    DebugDrawOwnerScope(const DebugDrawOwnerScope&) = delete;
    DebugDrawOwnerScope& operator=(const DebugDrawOwnerScope&) = delete;

    ViewFamilyDebugDraws& draws;
    ViewFamilyDebugDraws::Mark mark;
    uint64_t stableId;
};

/** UI: ordered draw list mirrors Clay's command sequence for correct scissor interleaving */
struct ViewFamilyUI
{
    static constexpr const char* COMPONENT_NAME = "ViewFamilyUI";

    Core::ArenaVector<UIDrawCommand> uiDrawList{};
    Core::ArenaVector<UIGlyphQuad> uiGlyphQuads{};
};

struct ViewFamily
{
    static constexpr const char* COMPONENT_NAME = "ViewFamily";
    using ACCESS_PARTS = Core::AccessParts<RenderView, ViewFamilyRenderables, ViewFamilyText, ViewFamilySprites, ViewFamilyFog, ViewFamilyLights, ViewFamilyBakedShadows, ViewFamilyProbes, ViewFamilyDDGIVolumes, ViewFamilySettings, ViewFamilyDebugDraws, ViewFamilyUI>;

    ViewFamily() = default;

    explicit ViewFamily(Core::Arena& arena, const ViewFamilyWatermarks& wm = {});

    ~ViewFamily() = default;

    ViewFamily(const ViewFamily&) = delete;

    ViewFamily& operator=(const ViewFamily&) = delete;

    ViewFamily(ViewFamily&&) = default;

    ViewFamily& operator=(ViewFamily&&) = default;

    RenderView mainView{};
    ViewFamilyRenderables renderables{};
    ViewFamilyText text{};
    ViewFamilySprites spriteDraws{};
    ViewFamilyFog fog{};
    ViewFamilyLights lights{};
    ViewFamilyBakedShadows bakedShadows{};
    ViewFamilyProbes probes{};
    ViewFamilyDDGIVolumes ddgiVolumes{};
    ViewFamilySettings settings{};
    ViewFamilyDebugDraws debugDraws{};
    ViewFamilyUI ui{};
};


/**
 * Cut: the view jumped; camera motion and screen-space history drop for one frame.
 * Flush: Cut plus every history ring, resource high-water mark and readback, after a GPU idle. A sharp change, so hide it behind a transition.
 */
enum class RenderReset : uint8_t
{
    None = 0,
    Cut,
    Flush,
};

/** requestId 0 = none; each requestId is drawn once. */
struct ShadowBakeRequest
{
    uint64_t requestId{0};
    LightInfo light{};
    uint32_t face{0};
    uint32_t resolution{0};
    float slopeBias{0.0f};
};

struct FrameBuffer
{
    /** Everything except the view family, whose parts are declared on their own. Do not list ViewFamily in ACCESS_PARTS: a frame buffer write would conflict with every gather. */
    static constexpr const char* COMPONENT_NAME = "FrameBuffer";

    FrameBuffer() = default;

    ~FrameBuffer() = default;

    FrameBuffer(const FrameBuffer&) = delete;

    FrameBuffer& operator=(const FrameBuffer&) = delete;

    FrameBuffer(FrameBuffer&&) = delete;

    FrameBuffer& operator=(FrameBuffer&&) = delete;

    static constexpr size_t FRAME_ARENA_RESERVE_BYTES = 256ull * 1024 * 1024;
    static constexpr uint32_t FRAME_ARENA_SHRINK_WINDOW = 120;
    static constexpr size_t FRAME_ARENA_SHRINK_RATIO = 2;

    void Initialize(Core::VirtualMemoryManager& vm, Core::AllocTag tag, const char* name);

    void Reinitialize();

    Core::VirtualArena frameArena{};
    bool bArenaPeakWarned{false};
    size_t shrinkWindowPeak{0};
    uint32_t shrinkWindowFrames{0};

    ViewFamilyWatermarks maxWatermarks{};
    ViewFamilyWatermarks windowWatermarks{};

    Core::TimeFrame timeFrame{};
    uint64_t renderFrame{0};
    uint32_t currentFrameBuffer{};
    Core::Array<uint32_t, 2> currentMousePosition{};
    SwapchainRecreateCommand swapchainRecreateCommand{};
    ViewportResizeCommand viewportResizeCommand{};
    ViewportRect presentRect{};

    Core::ArenaVector<ImageAcquireOperation> imageAcquireOperations;

    /** The one member that flows render -> game; read FRAMES_IN_FLIGHT frames later, so always stale. */
    uint64_t stableIdUnderCursor{0};

    uint64_t selectedStableId{0};

    // Written by WillEngine, before the game's frame prepare runs
    bool bDrawImgui = false;
    bool bLogRDG = false;

    DebugRenderParams debug{};

    ReSTIRParams restir{};
    DDGIParams ddgi{};
    ReflectionConfiguration reflection{};
    ReflectionProbeConfiguration reflectionProbe{};

    bool bTakeScreenshot{false};
    Core::InlineString<512> screenshotPath{};
    bool bCaptureProbeFace{false};

    uint32_t probeCaptureCropSize{0};
    ShadowBakeRequest shadowBake{};
    RenderReset renderReset = RenderReset::None;

private:
    /** Systems reach it through SystemRegistry::Frame, so access is checked. */
    ViewFamily mainViewFamily{};

    /** For the access-checked path only (SystemRegistry::Frame); anything else bypasses the check. */
    friend ViewFamily& MainViewFamily(FrameBuffer& frameBuffer) { return frameBuffer.mainViewFamily; }

    friend class Render::RenderThread;
};
} // Render

#endif //WILL_ENGINE_RENDER_INTERFACE_H
