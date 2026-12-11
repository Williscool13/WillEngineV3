//
// Created by William on 2025-12-22.
//

#include "debug_system.h"

#include <tracy/Tracy.hpp>

#include "audio/audio_manager.h"
#include "engine/include/engine_context.h"
#include "engine/engine_api.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/debug_gizmo_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "game/ballance/debug/debug_components.h"
#include "game/ballance/fwd_components.h"
#include "game/input/game_actions.h"
#include "physics/physics_world.h"
#include "platform/paths.h"

#ifdef WDEBUG
#include <algorithm>
#include <cstring>

#include "imgui.h"

#include "core/containers/arena_fixed_vector.h"
#include "engine/input/engine_actions.h"
#include "game/ballance/state.h"
#include "game/ballance/breakable/breakable_component.h"
#include "game/ballance/breakable/breakable_systems.h"
#include "game/ballance/sequence/sequence_component.h"
#endif

#if WILL_EDITOR
#include "engine/editor/edit_context.h"
#include "game/ballance/progress/progress_component.h"
#include "game/ballance/progress/progress_systems.h"
#endif

namespace Ballance
{
#ifdef WDEBUG
static void UpdateDebugMenu(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);
#endif

void DebugUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
#ifdef WDEBUG
    UpdateDebugMenu(ctx, state, registry);
#endif
    if (state->input.GetActionState(Game::Actions::ACTION_DEBUG_PLAY_MUSIC).pressed) {
        auto musicPath = Platform::GetAssetPath() / "audio/the_entertainer.ogg";
        auto _musicPath = Core::Path(musicPath);
        Core::Handle<Audio::WillAudio> testMusic = registry.ServiceMut<Audio::AudioManager>().LoadAudio("test_music", _musicPath);
        registry.ServiceMut<Audio::AudioManager>().PlayMusic(testMusic);
    }
    if (state->input.GetActionState(Game::Actions::ACTION_DEBUG_MUSIC_VOL_LOW).pressed) {
        registry.ServiceMut<Audio::AudioManager>().SetMusicVolume(0.25f);
    }
    if (state->input.GetActionState(Game::Actions::ACTION_DEBUG_MUSIC_VOL_FULL).pressed) {
        registry.ServiceMut<Audio::AudioManager>().SetMusicVolume(1.0f);
    }
}

void DebugProcessPhysicsCollisions(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    for (const entt::entity entity : registry.View<Component::AntiGravityTag>()) {
        registry.Remove<Component::AntiGravityTag>(entity);
    }

    for (const auto& event : state->physics.resolvedAddedEvents) {
        entt::entity e1 = event.e1;
        entt::entity e2 = event.e2;
        if (e1 == entt::null || e2 == entt::null) continue;

        if (registry.Has<Component::FloorTag>(e2))
            registry.Set<Component::AntiGravityTag>(e1);
        else if (registry.Has<Component::FloorTag>(e1))
            registry.Set<Component::AntiGravityTag>(e2);
    }


}

void DebugApplyGroundForces(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::AntiGravityTag, Component::PhysicsBodyRuntime>();
    for (const auto& [entity, body] : view.each()) {
        registry.Service<Physics::PhysicsWorld>().AddImpulse(body.bodyID, Vec3(0, 100.0f, 0));
    }
}

#ifdef WDEBUG
void DebugRender(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Render::ViewFamilyDebugDraws& debugDraws = registry.FrameMut<Render::ViewFamilyDebugDraws>();
    auto view = registry.View<Component::DebugGizmoComponent, Component::TransformComponent>();
    for (auto entity : view) {
        auto& gizmo = view.get<Component::DebugGizmoComponent>(entity);
        auto& transform = view.get<Component::TransformComponent>(entity);

        switch (gizmo.shape) {
        case Component::DebugGizmoShape::Sphere:
            DEBUG_ADD_SPHERE(debugDraws.debugSpheres, Render::DebugSphere{
                .center = transform.translation,
                .radius = gizmo.extents.x,
                .color = gizmo.color,
                .width = gizmo.lineWidth,
            });
            break;
        case Component::DebugGizmoShape::Box:
            DEBUG_ADD_BOX(debugDraws.debugBoxes, Render::DebugBox{
                .center = transform.translation,
                .extents = gizmo.extents,
                .rotation = transform.rotation,
                .color = gizmo.color,
                .width = gizmo.lineWidth,
            });
            break;
        default:
            break;
        }
    }
}
#endif

#ifdef WDEBUG
static constexpr const char* E_STOP_SEQUENCE = "Pillar Hall E-Stop";
static constexpr const char* STATION_A_UNDERSIDE_SEQUENCE = "Bundle Underside";
static constexpr const char* STATION_A_CRATE_PREFIX = "Bundle Crate ";

static bool MatchesFilter(const char* name, const char* filter)
{
    return filter[0] == '\0' || std::strstr(name, filter) != nullptr;
}

static void DrawPlayerSection(State* gameState)
{
    ImGui::SeparatorText("Player");
    PhysicsCharacter* character = gameState->playerController.GetCharacter();
    if (!character) {
        ImGui::TextDisabled("No player (Play only)");
        return;
    }
    int32_t airJumps = static_cast<int32_t>(character->GetAirJumps());
    if (ImGui::InputInt("Air jumps", &airJumps)) {
        character->SetAirJumps(static_cast<uint32_t>(std::max(airJumps, 0)));
    }
    ImGui::Checkbox("Grapple", &character->GetGrapple().bUnlocked);
    ImGui::Checkbox("Grapple ranges", &gameState->debugMenu.bGrappleRanges);
}

static void SequenceButton(DebugMenuState& menu, Engine::SystemRegistry& registry, const char* label, const char* sequenceName)
{
    for (const auto& [entity, sequence, name] : registry.View<Component::SequenceComponent, Component::NameComponent>().each()) {
        if (std::strcmp(name.name.c_str(), sequenceName) != 0) { continue; }
        const auto* run = registry.TryGet<Component::SequenceRuntime>(entity);
        const bool bSpent = run && sequence.bOnce && run->bPlayed;
        ImGui::BeginDisabled(bSpent || (run && run->bPlaying));
        if (ImGui::Button(label)) { menu.pendingSequence = entity; }
        ImGui::EndDisabled();
        if (run && (run->bPlaying || bSpent)) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", run->bPlaying ? "playing" : "done");
        }
        return;
    }
    ImGui::TextDisabled("No %s sequence loaded", sequenceName);
}

static void DrawSequenceSection(DebugMenuState& menu, Engine::SystemRegistry& registry)
{
    ImGui::SeparatorText("Pillar Hall");
    SequenceButton(menu, registry, "Press E-Stop", E_STOP_SEQUENCE);
    SequenceButton(menu, registry, "Station A: hit underside", STATION_A_UNDERSIDE_SEQUENCE);

    entt::entity crate = entt::null;
    for (const auto& [entity, breakable, name] : registry.View<Component::BreakableComponent, Component::NameComponent>().each()) {
        if (std::strncmp(name.name.c_str(), STATION_A_CRATE_PREFIX, std::strlen(STATION_A_CRATE_PREFIX)) == 0) {
            crate = entity;
            break;
        }
    }
    ImGui::BeginDisabled(crate == entt::null);
    if (ImGui::Button("Station A: break crate")) { menu.pendingBreak = crate; }
    ImGui::EndDisabled();
}

static void DrawBreakableSection(DebugMenuState& menu, Engine::SystemRegistry& registry)
{
    ImGui::SeparatorText("Breakables");
    ImGui::InputText("Filter", menu.breakFilter, sizeof(menu.breakFilter));
    if (ImGui::Button("Break all matching")) { menu.bPendingBreakMatching = true; }
    if (ImGui::BeginChild("##breakables", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
        for (const auto& [entity, breakable, name] : registry.View<Component::BreakableComponent, Component::NameComponent>().each()) {
            if (!MatchesFilter(name.name.c_str(), menu.breakFilter)) { continue; }
            ImGui::PushID(static_cast<int32_t>(entt::to_integral(entity)));
            if (ImGui::SmallButton("Break")) { menu.pendingBreak = entity; }
            ImGui::SameLine();
            ImGui::TextUnformatted(name.name.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

static void DrawDebugMenuSections(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    State* gameState = ctx->GetGameState<State>();
    if (!Engine::IsRunning(state)) {
        ImGui::TextDisabled("Debug actions need Play or Simulate");
        return;
    }
    DrawPlayerSection(gameState);
    DrawSequenceSection(gameState->debugMenu, registry);
    DrawBreakableSection(gameState->debugMenu, registry);
}

#if WILL_EDITOR
static void DrawProgressSection(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ImGui::SeparatorText("Progress");
    for (const auto& [entity, progress] : registry.View<Component::ProgressComponent>().each()) {
        const bool bRunning = Engine::IsRunning(state);
        const uint64_t flags = GetProgressFlags(registry);
        ImGui::TextDisabled(bRunning ? "Live flags; click to set" : "Set when Play starts");
        for (uint32_t i = 0; i < progress.flags.Size(); ++i) {
            ImGui::PushID(static_cast<int32_t>(i));
            const char* label = progress.flags[i].name.c_str();
            if (bRunning) {
                bool bSet = IsProgressFlagSet(flags, static_cast<int32_t>(i));
                ImGui::BeginDisabled(bSet);
                if (ImGui::Checkbox(label, &bSet)) { SetProgressFlag(registry, i); }
                ImGui::EndDisabled();
            }
            else {
                bool bStartSet = progress.flags[i].bStartSet;
                if (ImGui::Checkbox(label, &bStartSet)) {
                    Engine::EditContext edit(ctx, state, registry, Core::Span<const entt::entity>(&entity, 1));
                    edit.Modify<Component::ProgressComponent>([i, bStartSet](Component::ProgressComponent& c) {
                        if (i < c.flags.Size()) { c.flags[i].bStartSet = bStartSet; }
                    });
                }
            }
            ImGui::PopID();
        }
        return;
    }
    ImGui::TextDisabled("No ProgressComponent in the scene");
}
#endif

void DrawDebugMenu(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
#if WILL_EDITOR
    DrawProgressSection(ctx, state, registry);
    DrawDebugMenuSections(ctx, state, registry);
#else
    DebugMenuState& menu = ctx->GetGameState<State>()->debugMenu;
    if (!menu.bOpen) { return; }
    ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(340.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Ballance Debug", &menu.bOpen)) {
        DrawDebugMenuSections(ctx, state, registry);
    }
    ImGui::End();
#endif
}

#if !WILL_EDITOR
static void ToggleDebugMenuWindow(Engine::EngineContext* ctx, Engine::EngineState* state, DebugMenuState& menu)
{
    const Engine::InputState& input = state->input;
    if (input.GetActionState(Engine::Actions::ACTION_MODIFIER_CTRL).down && input.GetActionState(Engine::Actions::ACTION_MODIFIER_SHIFT).down &&
        input.GetActionState(Game::Actions::ACTION_DEBUG_MENU).pressed) {
        menu.bOpen = !menu.bOpen;
    }
    if (menu.bOpen == menu.bShown) { return; }
    menu.bShown = menu.bOpen;
    ctx->bDrawGameImgui = menu.bOpen;
    if (menu.bOpen) {
        menu.prevContext = state->inputContext;
        state->inputContext = Engine::InputContext::Menu;
        ctx->setCursorHiddenFn(false);
    }
    else if (state->inputContext == Engine::InputContext::Menu) {
        state->inputContext = menu.prevContext;
        ctx->setCursorHiddenFn(menu.prevContext == Engine::InputContext::Gameplay);
    }
}
#endif

static void ApplyDebugMenuClicks(Engine::EngineContext* ctx, DebugMenuState& menu, Engine::SystemRegistry& registry)
{
    if (menu.pendingSequence != entt::null && registry.Valid(menu.pendingSequence)) {
        registry.Set<Component::SequencePlayRequest>(menu.pendingSequence);
    }
    if (menu.pendingBreak != entt::null && registry.Valid(menu.pendingBreak)) {
        Break(ctx, menu.pendingBreak, registry);
    }
    if (menu.bPendingBreakMatching) {
        auto view = registry.View<Component::BreakableComponent>();
        auto matching = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), std::max(view.size(), size_t{1}));
        for (const entt::entity entity : view) {
            const auto* name = registry.TryGet<Component::NameComponent>(entity);
            if (name && MatchesFilter(name->name.c_str(), menu.breakFilter)) { matching.PushBack(entity); }
        }
        for (const entt::entity entity : matching) {
            Break(ctx, entity, registry);
        }
    }
}

static void UpdateDebugMenu(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    DebugMenuState& menu = ctx->GetGameState<State>()->debugMenu;
#if !WILL_EDITOR
    ToggleDebugMenuWindow(ctx, state, menu);
#endif
    if (Engine::IsRunning(state)) { ApplyDebugMenuClicks(ctx, menu, registry); }
    menu.pendingSequence = entt::null;
    menu.pendingBreak = entt::null;
    menu.bPendingBreakMatching = false;
}
#endif
} // Ballance
