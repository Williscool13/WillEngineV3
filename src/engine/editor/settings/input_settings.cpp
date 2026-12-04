//
// Created by William on 2026-07-06.
//

#include "input_settings.h"

#include "imgui.h"

#include "engine/input/input_names.h"
#include "engine/engine_api.h"
#include "engine/input/input_rebinding.h"
#include "engine/input_config.h"
#include "engine/profiles/profile_library.h"

namespace Engine
{
static const char* BindingSourceLabel(const Engine::BindingSource& source)
{
    switch (source.type) {
        case Engine::BindingSourceType::Key: return Engine::GetKeyName(source.key);
        case Engine::BindingSourceType::MouseButton: return Engine::GetMouseButtonName(source.mouseButton);
        case Engine::BindingSourceType::GamepadButton: return Engine::GetGamepadButtonName(source.gamepadButton);
        case Engine::BindingSourceType::GamepadAxis: return "Gamepad Axis";
    }
    return "?";
}

static void DrawInputProfiles(Engine::EngineState* state)
{
    Engine::ProjectConfig& cfg = state->projectConfig;
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::BeginCombo("Profile##inputprofile", cfg.activeInputProfile.IsEmpty() ? "Default" : cfg.activeInputProfile.c_str())) {
        if (ImGui::Selectable("Default", cfg.activeInputProfile.IsEmpty())) {
            cfg.activeInputProfile = Core::InlineString<64>();
            Engine::LoadAndApplyInputConfig(state->input, cfg);
            Engine::WriteProjectConfig(cfg, state->allocator);
        }

        Engine::Profiles::ProfileName names[Engine::Profiles::MAX_PROFILES];
        const uint32_t count = Engine::Profiles::ListInputProfiles(names, Engine::Profiles::MAX_PROFILES);
        for (uint32_t i = 0; i < count; ++i) {
            if (ImGui::Selectable(names[i].c_str(), cfg.activeInputProfile == names[i])) {
                cfg.activeInputProfile = names[i];
                Engine::InputConfig loaded{};
                Engine::Profiles::LoadInputProfile(names[i].c_str(), loaded);
                Engine::ApplyInputOverrides(state->input, loaded);
                Engine::WriteProjectConfig(cfg, state->allocator);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(cfg.activeInputProfile.IsEmpty());
    if (ImGui::Button("Delete##inputprofile")) {
        Engine::Profiles::DeleteInputProfile(cfg.activeInputProfile.c_str());
        cfg.activeInputProfile = Core::InlineString<64>();
        Engine::SaveInputConfig(state->input, cfg, state->allocator);
        Engine::WriteProjectConfig(cfg, state->allocator);
    }
    ImGui::EndDisabled();

    ImGui::SetNextItemWidth(180.0f);
    ImGui::InputText("##inputnewname", state->editor.inputProfileNewName, sizeof(state->editor.inputProfileNewName));
    ImGui::SameLine();
    if (ImGui::Button("Save As##inputprofile") && state->editor.inputProfileNewName[0] != '\0') {
        Engine::Profiles::SaveInputProfile(state->editor.inputProfileNewName, Engine::BuildInputConfigFromState(state->input), state->allocator);
        cfg.activeInputProfile = Core::InlineString<64>(state->editor.inputProfileNewName);
        Engine::WriteProjectConfig(cfg, state->allocator);
        state->editor.inputProfileNewName[0] = '\0';
    }
}

void DrawInputBindingsWindow(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_INPUT_BINDINGS];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_INPUT_BINDINGS].title, &bOpen)) {
        DrawInputProfiles(state);
        ImGui::Separator();

        for (const DisplayedAction& displayed : state->input.displayedActions) {
            ImGui::SeparatorText(displayed.name.c_str());

            const Core::InlineVector<size_t, 8> rows = Engine::EnumerateBindingRows(state->input, displayed.action);
            for (size_t idx = 0; idx < rows.Size(); ++idx) {
                const size_t row = rows[idx];
                const Engine::ActionBinding& binding = state->input.bindings[row];
                ImGui::PushID(static_cast<int>(row));

                if (binding.shape != Engine::BindingShape::Discrete) {
                    ImGui::TextDisabled("%s", binding.shape == Engine::BindingShape::Axis2DComposite ? "WASD (keyboard, not rebindable yet)" : "Left Stick (gamepad, not rebindable yet)");
                    ImGui::PopID();
                    continue;
                }

                const bool isCapturingThisRow = state->input.bCaptureActive && state->input.captureTargetBindingRow == row;
                if (isCapturingThisRow) {
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Press any key/button... (ESC to cancel)");
                }
                else {
                    ImGui::Text("%s", BindingSourceLabel(binding.source));
                    ImGui::SameLine();
                    ImGui::BeginDisabled(state->input.bCaptureActive);
                    if (ImGui::Button("Rebind")) {
                        Engine::BeginCapture(state->input, row);
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Reset")) {
                        Engine::ResetBindingToDefault(state->input, row);
                    }
                }
                ImGui::PopID();
            }
        }
    }
    ImGui::End();
}
} // Engine
