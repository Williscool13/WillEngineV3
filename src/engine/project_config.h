//
// Created by William on 2026-04-22.
//

#ifndef WILL_ENGINE_PROJECT_CONFIG_H
#define WILL_ENGINE_PROJECT_CONFIG_H

#include "core/containers/inline_path.h"
#include "core/containers/inline_string.h"
#include "core/containers/vector.h"
#include "core/string_id.h"
#include "core/types/math.h"
#include "render/interface/render_interface.h"

namespace Core
{
class TlsfAllocator;
}

namespace Engine
{
static constexpr int MAX_CAMERA_PRESETS = 9;
static constexpr int MAX_SCENE_SLOTS = 9;

enum class LightDebugDrawMode : uint8_t { None, Selected, All };

/** Editor object types with viewport sprites and debug draws. */
enum EditorObjectBits : uint32_t
{
    EDITOR_OBJECT_AREA_LIGHT = 1u << 0,
    EDITOR_OBJECT_SPHERE_LIGHT = 1u << 1,
    EDITOR_OBJECT_DIRECTIONAL_LIGHT = 1u << 2,
    EDITOR_OBJECT_REFLECTION_PROBE = 1u << 3,
    EDITOR_OBJECT_DDGI_VOLUME = 1u << 4,
    EDITOR_OBJECT_POST_PROCESS_VOLUME = 1u << 5,
    EDITOR_OBJECT_FOG_VOLUME = 1u << 6,
    EDITOR_OBJECT_ALL = (1u << 7) - 1u,
};

/** Bodies drawn: the union of the set bits up to AWAKE. The rest pick a colour or add a draw option per body. */
enum PhysicsDebugBits : uint32_t
{
    PHYSICS_DEBUG_SENSORS = 1u << 0,
    PHYSICS_DEBUG_TAGGED = 1u << 1,
    PHYSICS_DEBUG_SELECTED = 1u << 2,
    PHYSICS_DEBUG_ALL_BODIES = 1u << 3,
    PHYSICS_DEBUG_AWAKE = 1u << 4,
    PHYSICS_DEBUG_SLEEP_COLOR = 1u << 5,
    PHYSICS_DEBUG_MOTION_TYPE_COLOR = 1u << 6,
    PHYSICS_DEBUG_SHAPE_TYPE_COLOR = 1u << 7,
    PHYSICS_DEBUG_ISLAND_COLOR = 1u << 8,
    PHYSICS_DEBUG_HIDE_SHAPE = 1u << 9,
    PHYSICS_DEBUG_BOUNDS = 1u << 10,
    PHYSICS_DEBUG_CENTER_OF_MASS = 1u << 11,
    PHYSICS_DEBUG_WORLD_TRANSFORM = 1u << 12,
    PHYSICS_DEBUG_VELOCITY = 1u << 13,
    PHYSICS_DEBUG_MASS_INERTIA = 1u << 14,
    PHYSICS_DEBUG_SUPPORT_FUNCTION = 1u << 15,
    PHYSICS_DEBUG_SUPPORTING_FACE = 1u << 16,
    PHYSICS_DEBUG_BODY_SETS = PHYSICS_DEBUG_SENSORS | PHYSICS_DEBUG_TAGGED | PHYSICS_DEBUG_SELECTED | PHYSICS_DEBUG_ALL_BODIES | PHYSICS_DEBUG_AWAKE,
};

struct CameraPreset
{
    bool bSet{false};
    Vec3 translation{0.0f};
    Quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct SceneSlot
{
    StringID sceneId{0};
};

/** Probe bake pipeline settings; bake-owned, deliberately outside every lighting profile. */
struct ProbeBakeSettings
{
    int32_t settleFrames{240};
    int32_t captureSize{1024};
    bool bAutoConverge{true};
    bool bAutoFreeze{true};
    bool bGroundTruth{false};
    int32_t groundTruthSpp{8};
};

enum class VSyncMode : uint8_t
{
    Off,
    Full,
    /** Drops to every few vsyncs while frames keep missing their vblanks. */
    Auto,
    Vrr,
};

struct ProjectConfig
{
    StringID defaultScene{};
    /** Toolbar "Runtime" checkbox. */
    bool bUseRuntimeScenes{false};

    bool bLimitFps{false};
    int32_t frameLimitTarget{60};
    VSyncMode vsyncMode{VSyncMode::Auto};

    bool bAutoSaveProjectConfig{false};
    bool bAutoSaveLighting{false};
    bool bAutoSavePostProcess{false};

    /** Names of the lighting/post-process profiles to load on startup; their contents live in the .wprofile files, not here. */
    Core::InlineString<> activeLightingProfile{};
    Core::InlineString<> activePostProcessProfile{};
    Core::InlineString<> activeInputProfile{};

    /** Anti-aliasing is project-level (not bundled in any profile). */
    Render::AntiAliasingConfiguration aaConfig{};

    float resolutionScale{1.0f};
    bool bVolumetrics{true};

    /** World-space wireframe line widths, one field per debug-draw category. */
    float reflectionProbeLineWidth{0.02f};

    uint32_t editorSpriteMask{EDITOR_OBJECT_ALL};
    uint32_t editorDebugDrawMask{EDITOR_OBJECT_ALL};
    LightDebugDrawMode editorDebugDrawMode{LightDebugDrawMode::Selected};
    uint32_t editorPhysicsDebugMask{PHYSICS_DEBUG_SENSORS};

    /** Camera projection. Aspect is viewport-derived, far is infinite (reverse-Z). */
    float gameCameraFovDegrees{70.0f};
    float gameCameraNearPlane{0.1f};
    float editorCameraFovDegrees{70.0f};
    float editorCameraNearPlane{0.1f};

    // Optional
    bool gameCameraLockAspect{false};
    Vec2 gameCameraAspect{16.0f, 9.0f};

    /** Editor-camera transform bookmarks; shift-click a preset button to save, click to jump. */
    CameraPreset cameraPresets[MAX_CAMERA_PRESETS]{};

    SceneSlot sceneSlots[MAX_SCENE_SLOTS]{};

    ProbeBakeSettings probeBake{};

    [[nodiscard]] float ResolvedGameAspect(float viewportAspect) const
    {
        if (!gameCameraLockAspect) { return viewportAspect; }
        return gameCameraAspect.y > 0.0f ? gameCameraAspect.x / gameCameraAspect.y : viewportAspect;
    }
};

/**
 * Reads project.wconfig from the project root (parent of assets/).
 * @return a zeroed config if the file doesn't exist or fails to parse.
 */
ProjectConfig ReadProjectConfig();

/**
 * Writes project.wconfig to the project root (parent of assets/).
 * @param config
 * @param alloc backs the transient text buffer for the save
 * @return Returns true on success.
 */
bool WriteProjectConfig(const ProjectConfig& config, Core::TlsfAllocator* alloc);

void SerializeProjectConfig(const ProjectConfig& config, Core::Vector<std::byte>& body);

Core::Path GetProjectConfigPath();
} // Engine

#endif //WILL_ENGINE_PROJECT_CONFIG_H
