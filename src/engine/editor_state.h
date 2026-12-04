//
// Created by William on 2026-08-01.
//

#ifndef WILL_ENGINE_EDITOR_STATE_H
#define WILL_ENGINE_EDITOR_STATE_H

#include <cstdint>
#include <entt/entt.hpp>
#include <ImGuizmo.h>

#include "core/containers/arena_fixed_map.h"
#include "core/containers/inline_map.h"
#include "core/containers/inline_vector.h"
#include "core/containers/vector.h"
#include "core/string_id.h"
#include "core/types/math.h"
#include "engine/asset_manager.h"
#include "assets/ids/material_id.h"
#include "assets/ids/text_material_id.h"
#include "assets/ids/texture_id.h"
#include "assets/resources/sampler/sampler.h"
#include "core/containers/inline_string.h"
#include "engine/editor_texture_residency.h"
#include "engine/editor/editor_widgets.h"
#include "engine/editor/editor_windows.h"
#include "engine/editor/settings/graphics_settings_state.h"
#include "engine/editor/undo_stack.h"
#include "engine/systems/runtime_save.h"
#include "platform/file_utils.h"
#include "resources/scene/scene.h"

namespace Engine
{
constexpr uint32_t MAX_LOADED_SCENES = 8;

struct RuntimeSceneMetadata
{
    StringID sceneId;
};

enum class OpenAssetKind : uint8_t { Scene, Prefab, Material, LightingProfile, PostProcessProfile, ProjectConfig };

struct OpenAsset
{
    OpenAssetKind kind{OpenAssetKind::Scene};
    uint64_t id{0};
    Core::Path path{};
    uint64_t writeTime{0};
    uint64_t pendingWriteTime{0};
    Platform::FileLock lock{};
    Core::Vector<std::byte> body{};
    uint64_t contentHash{0};
    bool bConflictReported{false};
    bool bDeferReported{false};
};

enum class MaterialSort : uint8_t { Name, Usage, Id };
enum class MaterialGroup : uint8_t { Folder, Prefix, Flat };

enum MaterialFilterBits : uint32_t
{
    MATERIAL_FILTER_NONE = 0,
    MATERIAL_FILTER_IN_USE = 1u << 0,
    MATERIAL_FILTER_UNUSED = 1u << 1,
    MATERIAL_FILTER_EMISSIVE = 1u << 2,
    MATERIAL_FILTER_MASKED = 1u << 3,
    MATERIAL_FILTER_BLEND = 1u << 4,
    MATERIAL_FILTER_UNLIT = 1u << 5,
    MATERIAL_FILTER_CUSTOM_SAMPLER = 1u << 6,
};

/** One per material list; the browser and the inline selector keep independent filters. */
struct MaterialBrowserState
{
    char search[64]{};
    MaterialSort sort{MaterialSort::Name};
    MaterialGroup group{MaterialGroup::Folder};
    uint32_t filterFlags{MATERIAL_FILTER_NONE};
    bool bFilterWasActive{false};
};

enum class ScenesPopup : uint8_t { None, NewScene, NewFolder, RenameScene, RenameFolder, DeleteScene, ConfirmUnload };

struct ScenesPanelState
{
    char search[64]{};
    ScenesPopup request{ScenesPopup::None};
    StringID scene{};
    Core::Path folder{};
    char name[128]{};
    Core::InlineVector<StringID, MAX_LOADED_SCENES> unloadIds{};
};

struct SpawnPanelState
{
    int32_t selectedModel{0};
    char prefabName[128]{"New Prefab"};
    int32_t selectedPrefab{0};
};

struct OutlinerState
{
    float rowAdvance[2]{};
    int32_t pendingExpandAll{-1};
    StringID pendingExpandFolder{};
    entt::entity lastRevealed{entt::null};
    char folderNameBuffer[64]{};
};

struct TransformExpressionState
{
    uint32_t field{0};
    entt::entity entity{entt::null};
    bool bFocus{false};
    char buffer[64]{};
};

struct MaterialsPanelState
{
    bool bIncludeModelTextures{false};
    bool bIncludeBuiltinTextures{false};
    bool bIncludeProceduralTextures{true};
    Core::InlineString<128> selectedGroup{};
    char newMaterialName[128]{"new_material"};
    char newMaterialFolder[128]{};
    Assets::MaterialID deleteCandidate{Assets::MaterialID::INVALID};
    bool bDeleteRequested{false};
    Assets::TextureID pendingTexture{Assets::TextureID::INVALID};
    Assets::SamplerDesc pendingSampler{};
    Assets::TextureID pickerPreview{Assets::TextureID::INVALID};
    char pickerSearch[64]{};
    char textMaterialSearch[64]{};
    char newTextMaterialName[128]{"new_text_material"};
    Assets::TextureID texturesWindowPreview{Assets::TextureID::INVALID};
    char texturesWindowSearch[64]{};
};

struct EditorState
{
    EditorState() = default;
    explicit EditorState(Core::TlsfAllocator* allocator);
    ~EditorState() = default;

    // Gizmo
    ImGuizmo::OPERATION currentGizmoOperation{ImGuizmo::TRANSLATE};
    ImGuizmo::MODE currentGizmoMode{ImGuizmo::WORLD};
    bool bUniformScaleMode{true};
    bool bSnapEnabled{true};
    bool bSnapWorldGrid{true};
    float snapTranslation{0.05f};
    float snapRotation{15.0f};
    float snapScale{0.1f};
    bool bExclusiveGizmoActive{false};
    bool bExclusiveGizmoActivePrev{false};
    int32_t activeDotHandleId{-1};
    bool bTranslateGizmoDragging{false};
    bool bMultiGizmoDragging{false};
    Vec3 multiGizmoPrevTranslation{0.0f};

    /** Last Euler angles typed into an entity's rotation, shown while its rotation still matches so the fields never remap. */
    entt::entity rotationHintEntity{entt::null};
    Quat rotationHint{1.0f, 0.0f, 0.0f, 0.0f};
    Vec3 rotationHintDegrees{0.0f};
    TransformExpressionState transformExpression{};

    /** Bookmark bar row: 0 cam presets, 1 scene slots, 2 recordings. */
    int32_t bookmarkMode{0};

    // Scene management
    Core::InlineVector<RuntimeSceneMetadata, 8> loadedScenes{};
    Core::InlineVector<StringID, 8> modifiedScenes{};
    uint32_t sceneEditGeneration{0};
    Core::InlineMap<StringID, CachedRuntimeSceneStatus, 16> runtimeSceneStatus{};
    Core::Vector<OpenAsset> openAssets{};
    float openAssetPollTimer{0.0f};
    bool bAutoSave{false};
    float autoSaveInterval{60.0f};
    float autoSaveTimer{0.0f};
    ScenesPanelState scenesPanel{};

    // PIE
    Core::InlineVector<Scene, 8> pieSnapshot{};
    Core::InlineVector<Scene, 8> hotReloadSnapshot{};
    Vec3 pieCameraTranslation{};
    Quat pieCameraRotation{1.0f, 0.0f, 0.0f, 0.0f};

    StringID editingPrefabId{};
    entt::entity editingPrefabEntity{entt::null};

    // Entity selection
    Core::Vector<entt::entity> selectedEntities{};
    Core::Vector<entt::entity> prevSelectedEntities{};

    UndoStack undo{};

    bool windowOpen[EDITOR_WINDOW_COUNT]{};
    bool windowOpenSaved[EDITOR_WINDOW_COUNT]{};

    /** Window close with unsaved scenes opens the quit prompt instead; confirmed lets the next quit through. */
    bool bQuitPromptRequested{false};
    bool bQuitConfirmed{false};

    // Scene browser filter + selection
    char sceneBrowserSearch[64]{};
    StringID sceneBrowserComponentFilter{};
    entt::entity sceneBrowserSelectionAnchor{entt::null};
    bool sceneBrowserFilterWasActive{false};
    OutlinerState outliner{};
    SpawnPanelState spawnPanel{};

    // Inline hierarchy rename (F2)
    entt::entity renamingEntity{entt::null};
    char renameBuffer[128]{};
    bool renameRequestFocus{false};
    bool bExposeAllComponents{false};
    char addComponentSearch[64]{};

    entt::entity stuckBodies[16]{};
    uint32_t stuckBodyCount{0};

    // Folder selection
    Core::Vector<entt::entity> selectedFolders{};

    // Material browser
    MaterialBrowserState materialBrowser{};
    MaterialBrowserState materialSelector{};
    Assets::MaterialID selectedMaterial{Assets::MaterialID::INVALID};
    Assets::TextMaterialID selectedTextMaterial{Assets::TextMaterialID::INVALID};
    Assets::MaterialID renamingMaterial{Assets::MaterialID::INVALID};
    Assets::TextMaterialID renamingTextMaterial{Assets::TextMaterialID::INVALID};
    char materialRenameBuffer[128]{};
    bool bMaterialRenameRequestFocus{false};
    bool bMaterialListFocused{false};
    MaterialsPanelState materialsPanel{};
    GraphicsSettingsState graphicsSettings{};
    Widgets::WidgetState widgets{};
    bool bPhysicsLayersDirty{false};
    char inputProfileNewName[64]{};

    // ImGui textures
    EditorTextureResidency texResidency{};

    Core::ArenaFixedMap<Assets::TextureID, IAssetLoader::EditorTextureInfo>* textureInfoCache{nullptr};

    void ResetFrameCache()
    {
        textureInfoCache = nullptr;
    }
};
} // Engine

#endif //WILL_ENGINE_EDITOR_STATE_H
