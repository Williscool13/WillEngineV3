//
// Created by William on 2026-12-04.
//

#ifndef WILL_ENGINE_GRAPHICS_SETTINGS_STATE_H
#define WILL_ENGINE_GRAPHICS_SETTINGS_STATE_H

#include <imgui.h>

#include "core/containers/inline_string.h"
#include "engine/editor/mobility_assign.h"
#include "engine/include/engine_context.h"
#include "engine/profiles/profile_library.h"

namespace Engine
{
struct LightingBaseline
{
    Profiles::LightingProfileBundle bundle{};
    Core::InlineString<> name{};
    bool bValid{false};
};

struct PostProcessBaseline
{
    Render::PostProcessConfiguration config{};
    Core::InlineString<> name{};
    bool bValid{false};
};

struct GraphicsSettingsState
{
    /** Active profiles as on disk. */
    LightingBaseline lightingBaseline{};
    PostProcessBaseline postProcessBaseline{};
    char lightingNewName[64]{};
    char postProcessNewName[64]{};
    MobilityAssignResult lastMobilityAssign{};
    bool bMobilityAssigned{false};
    bool bEmissiveOnlyProblems{false};
    ImGuiTextFilter debugViewFilter{};
    ImGuiTextFilter lightingFilter{};
    ImGuiTextFilter postProcessFilter{};
    ReGIRCursorCell latchedReGIRCursor{};
    WorldGridCursorCell latchedWorldGridCursor{};
};
}

#endif //WILL_ENGINE_GRAPHICS_SETTINGS_STATE_H
