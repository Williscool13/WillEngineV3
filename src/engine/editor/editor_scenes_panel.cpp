//
// Created by William on 2026-09-29.
//

#include "editor_scene_panels.h"

#include <algorithm>
#include <cstring>

#include "imgui.h"
#include "engine/editor/editor_systems.h"
#include "engine/editor/probe_bake_system.h"
#include "engine/resources/scene/scene_format.h"
#include "engine/systems/runtime_save.h"
#include "engine/systems/scene_system.h"
#include "engine/include/engine_context.h"
#include "engine/engine_api.h"
#include "engine/asset_manager.h"
#include "utils/logging/log.h"
#include "engine/project_config.h"
#include "core/containers/arena_fixed_vector.h"
#include "platform/file_utils.h"
#include "platform/paths.h"

namespace Engine
{
static const char* PopupTitle(ScenesPopup popup)
{
    switch (popup) {
        case ScenesPopup::NewScene: return "New Scene";
        case ScenesPopup::NewFolder: return "New Folder";
        case ScenesPopup::RenameScene: return "Rename Scene";
        case ScenesPopup::RenameFolder: return "Rename Folder";
        case ScenesPopup::DeleteScene: return "Delete Scene";
        case ScenesPopup::ConfirmUnload: return "Unsaved Changes";
        default: return "";
    }
}

static int SnakeCaseFilter(ImGuiInputTextCallbackData* data)
{
    const ImWchar c = data->EventChar;
    if (c >= 'A' && c <= 'Z') { data->EventChar = static_cast<ImWchar>(c - 'A' + 'a'); }
    else if (c == ' ' || c == '-') { data->EventChar = '_'; }
    const ImWchar e = data->EventChar;
    return (e >= 'a' && e <= 'z') || (e >= '0' && e <= '9') || e == '_' ? 0 : 1;
}

static bool IsLoaded(const EngineState* state, StringID sceneId)
{
    for (const RuntimeSceneMetadata& scene : state->editor.loadedScenes) {
        if (scene.sceneId == sceneId) { return true; }
    }
    return false;
}

static bool IsNameInUse(EngineContext* ctx, EngineState* state, SystemRegistry& registry, const char* name)
{
    for (const auto& [id, meta] : registry.Assets().GetSceneCache()) {
        if (meta.sceneName == name) { return true; }
    }
    return false;
}

static std::string_view RelativeToRoot(const Core::Path& path)
{
    const Core::Path& root = Platform::GetScenePath();
    const std::string_view view = path.View();
    return view.size() > root.Size() ? view.substr(root.Size() + 1) : std::string_view{};
}

static void FolderText(const Core::Path& folder)
{
    const std::string_view relative = RelativeToRoot(folder);
    ImGui::Text("In scenes/%.*s", static_cast<int>(relative.size()), relative.data());
}

static bool IsInsideFolder(const Core::Path& path, const Core::Path& folder)
{
    const std::string_view view = path.View();
    return view.size() > folder.Size() && view.starts_with(folder.View()) && view[folder.Size()] == '/';
}

static bool IsFolderEmpty(EngineContext* ctx, EngineState* state, SystemRegistry& registry, const Core::Path& folder)
{
    for (const auto& [id, meta] : registry.Assets().GetSceneCache()) {
        if (IsInsideFolder(meta.source, folder)) { return false; }
    }
    for (const auto& [id, run] : registry.Assets().GetPlayCache()) {
        if (IsInsideFolder(run.source, folder)) { return false; }
    }
    for (const Core::Path& other : registry.Assets().GetSceneFolders()) {
        if (IsInsideFolder(other, folder)) { return false; }
    }
    return true;
}

static void Request(ScenesPanelState& panel, ScenesPopup popup, StringID scene, const Core::Path& folder, std::string_view name)
{
    panel.request = popup;
    panel.scene = scene;
    panel.folder = folder;
    const size_t len = std::min(name.size(), sizeof(panel.name) - 1);
    memcpy(panel.name, name.data(), len);
    panel.name[len] = '\0';
}

static void LoadAndActivate(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID sceneId)
{
    if (LoadSceneFromFile(ctx, state, registry, sceneId).bSuccess) {
        state->scene.currentSceneId = sceneId;
        SyncActiveScene(ctx, state, registry);
    }
}

static void RequestUnload(EngineContext* ctx, EngineState* state, SystemRegistry& registry, Core::Span<const StringID> sceneIds)
{
    state->editor.scenesPanel.unloadIds.Clear();
    bool bAnyModified = false;
    for (StringID id : sceneIds) {
        state->editor.scenesPanel.unloadIds.PushBack(id);
        bAnyModified |= state->editor.modifiedScenes.Contains(id);
    }
    if (bAnyModified) {
        state->editor.scenesPanel.request = ScenesPopup::ConfirmUnload;
        return;
    }
    UnloadScenes(ctx, state, registry, state->editor.scenesPanel.unloadIds);
    state->editor.scenesPanel.unloadIds.Clear();
}

void SyncActiveScene(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    if (!IsLoaded(state, state->scene.currentSceneId)) {
        state->scene.currentSceneId = state->editor.loadedScenes.IsEmpty() ? StringID{} : state->editor.loadedScenes[0].sceneId;
    }
    const auto* meta = registry.Assets().GetSceneMetadata(state->scene.currentSceneId);
    if (meta) {
        state->scene.currentSceneName = meta->sceneName;
    }
    else if (!state->scene.currentSceneId.IsValid()) {
        state->scene.currentSceneName.Clear();
    }
}

static void DrawRunsMenu(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID sceneId)
{
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
    ImGui::MenuItem("Skip captures", nullptr, &state->playtest.bSkipCaptures);
    ImGui::PopItemFlag();
    ImGui::Separator();
    const bool bRunBusy = state->playtest.bActive || !state->playtest.pendingPath.IsEmpty() || ProbeBakeActive(state);
    uint32_t runCount = 0;
    for (const auto& [id, run] : registry.Assets().GetPlayCache()) {
        if (run.sceneId != sceneId) { continue; }
        ++runCount;
        ImGui::PushID(static_cast<int>(id.id));
        if (ImGui::MenuItem(run.name.c_str(), Core::InlineString<32>::Format("%u events", run.eventCount).c_str(), false, !bRunBusy)) {
            state->playtest.Arm(run.source.c_str());
        }
        ImGui::PopID();
    }
    if (runCount == 0) {
        ImGui::TextDisabled("No .wplay for this scene");
    }
}

static void DrawRuntimeSceneStatus(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID sceneId, const IAssetLoader::CachedSceneMetadata& meta, bool bLoaded)
{
    if (!bLoaded) {
        const bool bExists = !meta.bUnsaved && Platform::FileExists(RuntimeScenePath(meta.source));
        ImGui::TextUnformatted(bExists ? "Saved (load to check if outdated)" : "None");
        return;
    }
    const RuntimeSceneStatus& status = GetRuntimeSceneStatus(ctx, state, registry, sceneId);
    if (!status.bExists) {
        ImGui::TextUnformatted("None");
        return;
    }
    if (!status.IsOutdated()) {
        ImGui::TextUnformatted("Saved");
        return;
    }
    constexpr ImVec4 ORANGE{1.0f, 0.6f, 0.2f, 1.0f};
    if (status.bUnreadable) {
        ImGui::TextColored(ORANGE, "Unreadable; resave");
        return;
    }
    ImGui::TextColored(ORANGE, "Outdated; resave");
    if (status.missing > 0) { ImGui::TextColored(ORANGE, "  %u gone from the scene", status.missing); }
    if (status.changed > 0) { ImGui::TextColored(ORANGE, "  %u changed, first '%s'", status.changed, status.firstChanged.c_str()); }
}

static void DrawSceneRow(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID sceneId, const IAssetLoader::CachedSceneMetadata& meta, bool bShowFolder)
{
    const bool bLoaded = IsLoaded(state, sceneId);
    const bool bActive = sceneId == state->scene.currentSceneId;
    const bool bModified = state->editor.modifiedScenes.Contains(sceneId);
    const bool bCanSave = ctx->bGameLoaded && !IsRunning(state);

    if (!bLoaded) { ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]); }
    const Core::InlineString<192> label = Core::InlineString<192>::Format("%s%s##scene%llu", meta.sceneName.c_str(), bModified ? " *" : "", static_cast<unsigned long long>(sceneId.id));
    if (ImGui::Selectable(label.c_str(), bActive, ImGuiSelectableFlags_AllowDoubleClick)) {
        if (bLoaded) {
            state->scene.currentSceneId = sceneId;
            SyncActiveScene(ctx, state, registry);
        }
        else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && state->editor.loadedScenes.Size() < MAX_LOADED_SCENES) {
            LoadAndActivate(ctx, state, registry, sceneId);
        }
    }
    if (!bLoaded) { ImGui::PopStyleColor(); }

    if (ImGui::IsItemHovered() && ImGui::BeginTooltip()) {
        ImGui::Text("%s\nid %llu\n%s", meta.source.c_str(), static_cast<unsigned long long>(sceneId.id), bLoaded ? "Click to make active" : "Double-click to load");
        ImGui::SeparatorText("Authored");
        ImGui::TextUnformatted(meta.bUnsaved ? "Never saved" : bModified ? "Unsaved changes" : "Saved");
        ImGui::SeparatorText("Runtime");
        DrawRuntimeSceneStatus(ctx, state, registry, sceneId, meta, bLoaded);
        ImGui::EndTooltip();
    }
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("SCENE_ASSET", &sceneId, sizeof(sceneId));
        ImGui::TextUnformatted(meta.sceneName.c_str());
        ImGui::EndDragDropSource();
    }

    if (ImGui::BeginPopupContextItem()) {
        if (!bLoaded) {
            if (ImGui::MenuItem("Load", nullptr, false, state->editor.loadedScenes.Size() < MAX_LOADED_SCENES)) {
                LoadAndActivate(ctx, state, registry, sceneId);
            }
        }
        else {
            if (ImGui::MenuItem("Make Active", nullptr, false, !bActive)) {
                state->scene.currentSceneId = sceneId;
                SyncActiveScene(ctx, state, registry);
            }
            ImGui::SeparatorText("Authored");
            if (ImGui::MenuItem("Save##authored", nullptr, false, bCanSave)) {
                SaveEditorScene(ctx, state, registry, sceneId);
            }
            if (!bCanSave && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Only in edit mode");
            }
            ImGui::SeparatorText("Runtime");
            if (ImGui::MenuItem("Save##runtime", nullptr, false, IsRunning(state) && !meta.bUnsaved)) {
                SaveRuntimeScene(ctx, state, registry, sceneId);
            }
            if (!IsRunning(state) && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Only while playing or simulating");
            }
            if (ImGui::MenuItem("Delete##runtime", nullptr, false, GetRuntimeSceneStatus(ctx, state, registry, sceneId).bExists)) {
                DeleteRuntimeScene(ctx, state, registry, sceneId);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Unload")) {
                RequestUnload(ctx, state, registry, Core::Span<const StringID>(&sceneId, 1));
            }
        }
        if (ImGui::BeginMenu("Runs", bActive)) {
            DrawRunsMenu(ctx, state, registry, sceneId);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Rename...")) {
            Request(state->editor.scenesPanel, ScenesPopup::RenameScene, sceneId, meta.source.Parent(), meta.sceneName.View());
        }
        if (ImGui::MenuItem("Set as Default Scene", nullptr, state->projectConfig.defaultScene == sceneId)) {
            state->projectConfig.defaultScene = sceneId;
            WriteProjectConfig(state->projectConfig, state->allocator);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Delete...", nullptr, false, !bLoaded)) {
            Request(state->editor.scenesPanel, ScenesPopup::DeleteScene, sceneId, meta.source.Parent(), meta.sceneName.View());
        }
        if (bLoaded && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Unload the scene before deleting it");
        }
        ImGui::EndPopup();
    }

    if (meta.bUnsaved) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "no file");
    }
    if (state->projectConfig.defaultScene == sceneId) {
        ImGui::SameLine();
        ImGui::TextDisabled("default");
    }
    if (bShowFolder) {
        const std::string_view folder = RelativeToRoot(meta.source.Parent());
        if (!folder.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%.*s", static_cast<int>(folder.size()), folder.data());
        }
    }
}

static void AcceptSceneDrop(EngineContext* ctx, EngineState* state, SystemRegistry& registry, const Core::Path& folder)
{
    if (!ImGui::BeginDragDropTarget()) { return; }
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_ASSET")) {
        const StringID sceneId = *static_cast<const StringID*>(payload->Data);
        if (const auto* meta = registry.Assets().GetSceneMetadata(sceneId); meta && meta->source.Parent() != folder) {
            registry.ServiceMut<Engine::AssetManager>().MoveScene(sceneId, folder / meta->source.Filename());
        }
    }
    ImGui::EndDragDropTarget();
}

struct SceneEntry
{
    StringID id;
    const IAssetLoader::CachedSceneMetadata* meta;
};

static void DrawFolder(EngineContext* ctx, EngineState* state, SystemRegistry& registry, const Core::Path& folder, bool bRoot)
{
    const std::string_view name = bRoot ? std::string_view{"scenes"} : folder.Filename();
    const ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanFullWidth | (bRoot ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    const bool bOpen = ImGui::TreeNodeEx(Core::InlineString<320>::Format("%.*s##%s", static_cast<int>(name.size()), name.data(), folder.c_str()).c_str(), flags);
    AcceptSceneDrop(ctx, state, registry, folder);

    if (ImGui::BeginPopupContextItem()) {
        if (ImGui::MenuItem("New Scene...")) { Request(state->editor.scenesPanel, ScenesPopup::NewScene, {}, folder, "new_scene"); }
        if (ImGui::MenuItem("New Folder...")) { Request(state->editor.scenesPanel, ScenesPopup::NewFolder, {}, folder, "new_folder"); }
        if (!bRoot) {
            ImGui::Separator();
            if (ImGui::MenuItem("Rename...")) { Request(state->editor.scenesPanel, ScenesPopup::RenameFolder, {}, folder, name); }
            const bool bEmpty = IsFolderEmpty(ctx, state, registry, folder);
            if (ImGui::MenuItem("Delete", nullptr, false, bEmpty)) {
                if (!Platform::RemoveEmptyDirectory(folder)) {
                    LOG_WARN(Engine, "Folder '{}' still holds files; not deleted", folder.c_str());
                }
                ctx->rescan.bScenes = true;
            }
            if (!bEmpty && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("Only empty folders can be deleted"); }
        }
        ImGui::EndPopup();
    }
    if (!bOpen) { return; }

    Core::ArenaFixedVector<const Core::Path*> subfolders(&ctx->editorArena.Get(), registry.Assets().GetSceneFolders().Size() + 1);
    for (const Core::Path& other : registry.Assets().GetSceneFolders()) {
        if (other.Parent() == folder) { subfolders.PushBack(&other); }
    }
    std::ranges::sort(subfolders, [](const Core::Path* a, const Core::Path* b) { return a->Filename() < b->Filename(); });
    for (const Core::Path* subfolder : subfolders) {
        DrawFolder(ctx, state, registry, *subfolder, false);
    }

    const auto& sceneCache = registry.Assets().GetSceneCache();
    Core::ArenaFixedVector<SceneEntry> scenes(&ctx->editorArena.Get(), sceneCache.Size() + 1);
    for (const auto& [id, meta] : sceneCache) {
        if (meta.source.Parent() == folder) { scenes.PushBack({id, &meta}); }
    }
    std::ranges::sort(scenes, [](const SceneEntry& a, const SceneEntry& b) { return a.meta->sceneName.View() < b.meta->sceneName.View(); });
    for (const SceneEntry& scene : scenes) {
        DrawSceneRow(ctx, state, registry, scene.id, *scene.meta, false);
    }
    ImGui::TreePop();
}

static void DrawSearchResults(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    const auto& sceneCache = registry.Assets().GetSceneCache();
    Core::ArenaFixedVector<SceneEntry> scenes(&ctx->editorArena.Get(), sceneCache.Size() + 1);
    for (const auto& [id, meta] : sceneCache) {
        if (meta.sceneName.Contains(state->editor.scenesPanel.search, Core::CaseSensitivity::Insensitive)) { scenes.PushBack({id, &meta}); }
    }
    std::ranges::sort(scenes, [](const SceneEntry& a, const SceneEntry& b) { return a.meta->sceneName.View() < b.meta->sceneName.View(); });
    for (const SceneEntry& scene : scenes) {
        DrawSceneRow(ctx, state, registry, scene.id, *scene.meta, true);
    }
    if (scenes.IsEmpty()) {
        ImGui::TextDisabled("No scene matches");
    }
}

static bool NameInput(ScenesPanelState& panel, bool bAppearing)
{
    if (bAppearing) { ImGui::SetKeyboardFocusHere(); }
    ImGui::SetNextItemWidth(260.0f);
    return ImGui::InputText("##name", panel.name, sizeof(panel.name),
                            ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll, SnakeCaseFilter);
}

static bool ConfirmButtons(const char* confirmLabel, bool bValid, bool bEnter)
{
    ImGui::BeginDisabled(!bValid);
    const bool bConfirm = ImGui::Button(confirmLabel) || (bEnter && bValid);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ImGui::CloseCurrentPopup();
    }
    if (bConfirm) {
        ImGui::CloseCurrentPopup();
    }
    return bConfirm;
}

static void DrawPopups(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    if (state->editor.scenesPanel.request != ScenesPopup::None) {
        ImGui::OpenPopup(PopupTitle(state->editor.scenesPanel.request));
        state->editor.scenesPanel.request = ScenesPopup::None;
    }

    const char* name = state->editor.scenesPanel.name;
    const bool bNameEmpty = name[0] == '\0';

    if (ImGui::BeginPopupModal(PopupTitle(ScenesPopup::NewScene), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        FolderText(state->editor.scenesPanel.folder);
        const bool bEnter = NameInput(state->editor.scenesPanel, ImGui::IsWindowAppearing());
        const bool bInUse = !bNameEmpty && IsNameInUse(ctx, state, registry, name);
        const bool bFull = state->editor.loadedScenes.Size() >= MAX_LOADED_SCENES;
        if (bInUse) { ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "A scene with this name already exists"); }
        if (bFull) { ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "%u scenes are loaded; unload one first", MAX_LOADED_SCENES); }
        if (ConfirmButtons("Create", !bNameEmpty && !bInUse && !bFull, bEnter)) {
            const StringID newId{Random::NextU64()};
            registry.ServiceMut<Engine::AssetManager>().RegisterScene(newId, state->editor.scenesPanel.folder / Core::InlineString<160>::Format("%s.wscene", name).c_str());
            state->editor.loadedScenes.PushBack({newId});
            state->editor.modifiedScenes.PushBack(newId);
            ++state->editor.sceneEditGeneration;
            state->scene.currentSceneId = newId;
            SyncActiveScene(ctx, state, registry);
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal(PopupTitle(ScenesPopup::NewFolder), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        FolderText(state->editor.scenesPanel.folder);
        const bool bEnter = NameInput(state->editor.scenesPanel, ImGui::IsWindowAppearing());
        const Core::Path target = state->editor.scenesPanel.folder / name;
        const bool bExists = !bNameEmpty && Platform::FileExists(target);
        if (bExists) { ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Already exists"); }
        if (ConfirmButtons("Create", !bNameEmpty && !bExists, bEnter)) {
            Platform::CreateDirectories(Core::InlineString<264>::Format("%s/", target.c_str()).c_str());
            ctx->rescan.bScenes = true;
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal(PopupTitle(ScenesPopup::RenameScene), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const auto* meta = registry.Assets().GetSceneMetadata(state->editor.scenesPanel.scene);
        const bool bEnter = NameInput(state->editor.scenesPanel, ImGui::IsWindowAppearing());
        const bool bSame = meta && meta->sceneName == name;
        const bool bInUse = !bNameEmpty && !bSame && IsNameInUse(ctx, state, registry, name);
        if (bInUse) { ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "A scene with this name already exists"); }
        if (ConfirmButtons("Rename", meta && !bNameEmpty && !bSame && !bInUse, bEnter)) {
            const Core::Path target = meta->source.Parent() / Core::InlineString<160>::Format("%s.wscene", name).c_str();
            if (registry.ServiceMut<Engine::AssetManager>().MoveScene(state->editor.scenesPanel.scene, target)) {
                SyncActiveScene(ctx, state, registry);
            }
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal(PopupTitle(ScenesPopup::RenameFolder), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const bool bEnter = NameInput(state->editor.scenesPanel, ImGui::IsWindowAppearing());
        const Core::Path target = state->editor.scenesPanel.folder.Parent() / name;
        const bool bSame = target == state->editor.scenesPanel.folder;
        const bool bExists = !bNameEmpty && !bSame && Platform::FileExists(target);
        if (bExists) { ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Already exists"); }
        if (ConfirmButtons("Rename", !bNameEmpty && !bSame && !bExists, bEnter)) {
            if (!Platform::RenameFile(state->editor.scenesPanel.folder, target)) {
                LOG_ERROR(Engine, "Failed to rename folder '{}' to '{}'", state->editor.scenesPanel.folder.c_str(), target.c_str());
            }
            ctx->rescan.bScenes = true;
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal(PopupTitle(ScenesPopup::DeleteScene), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        uint32_t runCount = 0;
        for (const auto& [id, run] : registry.Assets().GetPlayCache()) {
            if (run.sceneId == state->editor.scenesPanel.scene) { ++runCount; }
        }
        ImGui::Text("Move '%s' and its %u runs to the recycle bin?", name, runCount);
        if (ConfirmButtons("Delete", !IsLoaded(state, state->editor.scenesPanel.scene), false)) {
            registry.ServiceMut<Engine::AssetManager>().DeleteScene(state->editor.scenesPanel.scene);
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal(PopupTitle(ScenesPopup::ConfirmUnload), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("These scenes have unsaved changes:");
        for (StringID id : state->editor.scenesPanel.unloadIds) {
            if (!state->editor.modifiedScenes.Contains(id)) { continue; }
            const auto* meta = registry.Assets().GetSceneMetadata(id);
            ImGui::BulletText("%s", meta ? meta->sceneName.c_str() : "(unregistered)");
        }
        bool bUnload = false;
        ImGui::BeginDisabled(!ctx->bGameLoaded);
        if (ImGui::Button("Save and Unload")) {
            for (StringID id : state->editor.scenesPanel.unloadIds) {
                if (state->editor.modifiedScenes.Contains(id)) { SaveEditorScene(ctx, state, registry, id); }
            }
            bUnload = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Discard and Unload")) { bUnload = true; }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            state->editor.scenesPanel.unloadIds.Clear();
            ImGui::CloseCurrentPopup();
        }
        if (bUnload) {
            UnloadScenes(ctx, state, registry, state->editor.scenesPanel.unloadIds);
            state->editor.scenesPanel.unloadIds.Clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void DrawScenesPanel(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_SCENES];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_SCENES].title, &bOpen)) {
        const Core::Path& root = Platform::GetScenePath();

        if (ImGui::Button("New Scene")) { Request(state->editor.scenesPanel, ScenesPopup::NewScene, {}, root, "new_scene"); }
        ImGui::SameLine();
        if (ImGui::Button("New Folder")) { Request(state->editor.scenesPanel, ScenesPopup::NewFolder, {}, root, "new_folder"); }
        ImGui::SameLine();

        Core::InlineVector<StringID, MAX_LOADED_SCENES> loaded;
        Core::InlineVector<StringID, MAX_LOADED_SCENES> others;
        for (const RuntimeSceneMetadata& scene : state->editor.loadedScenes) {
            loaded.PushBack(scene.sceneId);
            if (scene.sceneId != state->scene.currentSceneId) { others.PushBack(scene.sceneId); }
        }
        ImGui::BeginDisabled(loaded.IsEmpty());
        if (ImGui::Button("Unload All")) { RequestUnload(ctx, state, registry, loaded); }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(others.IsEmpty());
        if (ImGui::Button("Unload Others")) { RequestUnload(ctx, state, registry, others); }
        ImGui::EndDisabled();
        ImGui::SameLine();

        ImGui::BeginDisabled(!ctx->bGameLoaded);
        if (ImGui::Checkbox("Auto-save", &state->editor.bAutoSave)) {
            state->editor.autoSaveTimer = 0.0f;
        }
        ImGui::EndDisabled();
        if (state->editor.bAutoSave && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Auto-save in %.0fs", state->editor.autoSaveInterval - state->editor.autoSaveTimer);
        }
        if (!ctx->bGameLoaded) {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Saving disabled: game.dll missing");
        }

        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##scene_search", "Search", state->editor.scenesPanel.search, sizeof(state->editor.scenesPanel.search));

        ImGui::BeginChild("##scene_tree");
        if (state->editor.scenesPanel.search[0] != '\0') {
            DrawSearchResults(ctx, state, registry);
        }
        else {
            DrawFolder(ctx, state, registry, root, true);
        }
        ImGui::EndChild();

        DrawPopups(ctx, state, registry);
    }
    ImGui::End();
}
}
