//
// Created by William on 2026-09-29.
//

#include "editor_windows.h"

#include <cstring>

#include "imgui.h"
#include "engine/editor/editor_systems.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/material_manager.h"
#include "engine/project_config.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"
#include "engine/systems/scene_system.h"
#include "platform/file_utils.h"
#include "platform/paths.h"

namespace Engine
{
static Core::Path GetEditorConfigPath()
{
    return Platform::GetConfigPath() / "editor.wconfig";
}

void ReadEditorWindowConfig(EngineState* state)
{
    bool* open = state->editor.windowOpen;
    for (uint32_t i = 0; i < EDITOR_WINDOW_COUNT; ++i) {
        open[i] = EDITOR_WINDOWS[i].bDefaultOpen;
    }

    Platform::ScopedFileMapping map(GetEditorConfigPath());
    if (map.data) {
        const Core::TextReader windows = Core::TextReader(map.data, map.size).Block("windows");
        for (uint32_t i = 0; i < EDITOR_WINDOW_COUNT; ++i) {
            open[i] = windows.Bool(EDITOR_WINDOWS[i].key, open[i]);
        }
    }
    memcpy(state->editor.windowOpenSaved, open, sizeof(state->editor.windowOpenSaved));
}

static void WriteEditorWindowConfig(EngineState* state)
{
    Core::Vector<std::byte> body(state->allocator, Core::AllocTag::EngineState);
    Core::TextWriter w(body);
    w.BeginBlock("windows");
    for (uint32_t i = 0; i < EDITOR_WINDOW_COUNT; ++i) {
        w.Key(EDITOR_WINDOWS[i].key, state->editor.windowOpen[i]);
    }
    w.EndBlock();
    Platform::WriteFile(GetEditorConfigPath(), body.Data(), body.Size());
    memcpy(state->editor.windowOpenSaved, state->editor.windowOpen, sizeof(state->editor.windowOpenSaved));
}

static bool IsSceneLoaded(const EngineState* state, StringID sceneId)
{
    for (const RuntimeSceneMetadata& scene : state->editor.loadedScenes) {
        if (scene.sceneId == sceneId) { return true; }
    }
    return false;
}

static void DrawFileMenu(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    const StringID current = state->scene.currentSceneId;
    const bool bCanSave = ctx->bGameLoaded && !IsRunning(state);

    ImGui::BeginDisabled(!bCanSave || !IsSceneLoaded(state, current));
    if (ImGui::MenuItem(Core::InlineString<160>::Format("Save '%s'", state->scene.currentSceneName.c_str()).c_str(), "Ctrl+S")) {
        SaveEditorScene(ctx, state, registry, current);
    }
    ImGui::EndDisabled();

    ImGui::BeginDisabled(!bCanSave || !HasUnsavedEdits(state, registry));
    if (ImGui::MenuItem("Save All", "Ctrl+Shift+S")) {
        SaveModifiedScenes(ctx, state, registry);
    }
    ImGui::EndDisabled();
    if (!ctx->bGameLoaded && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Saving disabled: game.dll missing");
    }

    ImGui::Separator();
    ImGui::BeginDisabled(!current.IsValid());
    if (ImGui::MenuItem("Set as Default Scene", nullptr, current.IsValid() && state->projectConfig.defaultScene == current)) {
        state->projectConfig.defaultScene = current;
        WriteProjectConfig(state->projectConfig, state->allocator);
    }
    ImGui::EndDisabled();

    ImGui::Separator();
    if (ImGui::MenuItem("Exit")) {
        if (!HasUnsavedEdits(state, registry)) { state->requests.bRequestedQuit = true; }
        else { state->editor.bQuitPromptRequested = true; }
    }
}

static void DrawQuitPrompt(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    constexpr const char* QUIT_POPUP = "Unsaved Changes##quit";
    if (state->editor.bQuitPromptRequested) {
        state->editor.bQuitPromptRequested = false;
        ImGui::OpenPopup(QUIT_POPUP);
    }
    if (!ImGui::BeginPopupModal(QUIT_POPUP, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) { return; }

    ImGui::TextUnformatted("These have unsaved changes:");
    for (StringID sceneId : state->editor.modifiedScenes) {
        const auto* meta = registry.Assets().GetSceneMetadata(sceneId);
        ImGui::BulletText("%s", meta ? meta->sceneName.c_str() : "(unregistered)");
    }
    const MaterialManager& materials = registry.Service<MaterialManager>();
    for (const Assets::MaterialID id : materials.GetUnsavedMaterials()) {
        const Assets::Material* mat = materials.GetMaterial(id);
        ImGui::BulletText("material %s", mat ? mat->name.c_str() : "(missing)");
    }

    auto quit = [&]() {
        state->editor.bQuitConfirmed = true;
        state->requests.bRequestedQuit = true;
        ImGui::CloseCurrentPopup();
    };
    const bool bCanSave = ctx->bGameLoaded && !IsRunning(state);
    ImGui::BeginDisabled(!bCanSave);
    if (ImGui::Button("Save All and Quit")) {
        SaveModifiedScenes(ctx, state, registry);
        quit();
    }
    ImGui::EndDisabled();
    if (!bCanSave && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(ctx->bGameLoaded ? "Stop play first" : "Saving disabled: game.dll missing");
    }
    ImGui::SameLine();
    if (ImGui::Button("Quit Without Saving")) { quit(); }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) { ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
}

static void DrawEditMenu(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    UndoStack& undo = state->editor.undo;
    const bool bEditing = state->inputContext == InputContext::Editor;

    ImGui::BeginDisabled(!bEditing || !undo.CanUndo());
    if (ImGui::MenuItem("Undo", "Ctrl+Z")) { undo.Undo(ctx, state, registry); }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!bEditing || !undo.CanRedo());
    if (ImGui::MenuItem("Redo", "Ctrl+Y")) { undo.Redo(ctx, state, registry); }
    ImGui::EndDisabled();

    ImGui::Separator();
    ImGui::MenuItem(EDITOR_WINDOWS[EDITOR_WINDOW_UNDO_HISTORY].title, nullptr, &state->editor.windowOpen[EDITOR_WINDOW_UNDO_HISTORY]);
}

static void DrawWindowMenu(EngineState* state)
{
    const char* group = EDITOR_WINDOWS[0].group;
    for (uint32_t i = 0; i < EDITOR_WINDOW_COUNT; ++i) {
        if (strcmp(group, EDITOR_WINDOWS[i].group) != 0) {
            group = EDITOR_WINDOWS[i].group;
            ImGui::Separator();
        }
        ImGui::MenuItem(EDITOR_WINDOWS[i].title, nullptr, &state->editor.windowOpen[i]);
    }
}

void DrawEditorMenuBar(EngineContext* ctx, EngineState* state)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Editor/MenuBar"};
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            DrawFileMenu(ctx, state, registry);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            DrawEditMenu(ctx, state, registry);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Window")) {
            DrawWindowMenu(state);
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
    DrawQuitPrompt(ctx, state, registry);

    if (memcmp(state->editor.windowOpen, state->editor.windowOpenSaved, sizeof(state->editor.windowOpenSaved)) != 0) {
        WriteEditorWindowConfig(state);
    }
}
} // Engine
