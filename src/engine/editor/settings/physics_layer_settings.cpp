//
// Created by William on 2026-11-05.
//

#include "physics_layer_settings.h"

#include <cstring>

#include "imgui.h"

#include "engine/engine_api.h"
#include "engine/editor/editor_windows.h"
#include "engine/core/system_registry.h"
#include "physics/physics_world.h"
#include "engine/physics_layer_config.h"

namespace Engine
{
static bool DrawLayerList(PhysicsLayerConfig& config)
{
    bool bChanged = false;
    if (!ImGui::BeginTable("##physicslayers", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) { return false; }
    ImGui::TableSetupColumn("Id");
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Static");
    ImGui::TableHeadersRow();
    for (uint16_t i = 0; i < Physics::Layers::MAX_LAYERS; ++i) {
        if (config.names[i].IsEmpty()) { continue; }
        ImGui::PushID(i);
        ImGui::TableNextRow();
        const bool bEngine = IsEngineLayer(i);
        ImGui::BeginDisabled(bEngine);

        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%u", i);

        ImGui::TableSetColumnIndex(1);
        char name[32];
        memcpy(name, config.names[i].c_str(), config.names[i].Size() + 1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText("##name", name, sizeof(name))) {
            config.names[i] = Core::InlineString<32>(name);
            if (name[0] == '\0') { config.layers[i] = {}; }
            bChanged = true;
        }

        ImGui::TableSetColumnIndex(2);
        bChanged |= ImGui::Checkbox("##static", &config.layers[i].bStatic);
        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Static layers share the non-moving broad phase and never collide with each other. Bodies already created keep their broad phase until the scene reloads."); }

        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndTable();

    for (uint16_t i = 0; i < Physics::Layers::MAX_LAYERS; ++i) {
        if (!config.names[i].IsEmpty()) { continue; }
        if (ImGui::Button("Add Layer")) {
            config.names[i] = Core::InlineString<32>::Format("Layer%u", i);
            config.layers[i] = {};
            bChanged = true;
        }
        break;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Clear a name to remove its layer");
    return bChanged;
}

static bool DrawCollisionMatrix(PhysicsLayerConfig& config)
{
    uint16_t named[Physics::Layers::MAX_LAYERS];
    int count = 0;
    for (uint16_t i = 0; i < Physics::Layers::MAX_LAYERS; ++i) {
        if (!config.names[i].IsEmpty()) { named[count++] = i; }
    }

    bool bChanged = false;
    const ImGuiTableFlags flags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_HighlightHoveredColumn;
    if (!ImGui::BeginTable("##collisionmatrix", count + 1, flags)) { return false; }
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_NoHide);
    for (int c = count - 1; c >= 0; --c) {
        ImGui::TableSetupColumn(config.names[named[c]].c_str(), ImGuiTableColumnFlags_AngledHeader | ImGuiTableColumnFlags_WidthFixed);
    }
    ImGui::TableAngledHeadersRow();
    for (int r = 0; r < count; ++r) {
        const uint16_t a = named[r];
        ImGui::PushID(a);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(config.names[a].c_str());
        for (int c = count - 1; c >= r; --c) {
            const uint16_t b = named[c];
            if (!ImGui::TableSetColumnIndex(count - c)) { continue; }
            Physics::LayerDesc& da = config.layers[a];
            Physics::LayerDesc& db = config.layers[b];
            const bool bBothStatic = da.bStatic && db.bStatic;
            bool bOn = !bBothStatic && (da.collidesWith & Physics::Layers::Bit(b)) != 0 && (db.collidesWith & Physics::Layers::Bit(a)) != 0;
            ImGui::PushID(b);
            ImGui::BeginDisabled(bBothStatic);
            if (ImGui::Checkbox("##pair", &bOn)) {
                da.collidesWith = bOn ? da.collidesWith | Physics::Layers::Bit(b) : da.collidesWith & ~Physics::Layers::Bit(b);
                db.collidesWith = bOn ? db.collidesWith | Physics::Layers::Bit(a) : db.collidesWith & ~Physics::Layers::Bit(a);
                bChanged = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s / %s%s", config.names[a].c_str(), config.names[b].c_str(), bBothStatic ? ": both static" : "");
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    return bChanged;
}

void DrawPhysicsLayersWindow(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_PHYSICS_LAYERS];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_PHYSICS_LAYERS].title, &bOpen)) {
        PhysicsLayerConfig& config = state->physics.layers;
        bool bChanged = false;

        ImGui::BeginDisabled(!state->editor.bPhysicsLayersDirty);
        if (ImGui::Button("Save")) {
            state->editor.bPhysicsLayersDirty = !WritePhysicsLayerConfig(config, state->allocator);
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert")) {
            config = ReadPhysicsLayerConfig();
            bChanged = true;
            state->editor.bPhysicsLayersDirty = false;
        }
        ImGui::EndDisabled();
        if (state->editor.bPhysicsLayersDirty) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Unsaved changes");
        }

        ImGui::SeparatorText("Layers");
        if (DrawLayerList(config)) {
            bChanged = true;
            state->editor.bPhysicsLayersDirty = true;
        }
        ImGui::SeparatorText("Collisions");
        if (DrawCollisionMatrix(config)) {
            bChanged = true;
            state->editor.bPhysicsLayersDirty = true;
        }

        if (bChanged) {
            ApplyPhysicsLayerConfig(registry.ServiceMut<Physics::PhysicsWorld>(), config);
        }
    }
    ImGui::End();
}
} // Engine
