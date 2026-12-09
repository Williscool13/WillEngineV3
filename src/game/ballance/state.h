//
// Created by William on 2026-07-15.
//

#ifndef WILL_ENGINE_BALLANCE_STATE_H
#define WILL_ENGINE_BALLANCE_STATE_H

#include "engine/input/input_binding.h"
#include "game/ballance/player/physics_player_controller.h"

namespace Ballance
{
struct DebugMenuState
{
    bool bOpen{false};
    bool bShown{false};
    Engine::InputContext prevContext{Engine::InputContext::Gameplay};
    char breakFilter[64]{"Corner Pillar"};
    entt::entity pendingBreak{entt::null};
    entt::entity pendingSequence{entt::null};
    bool bPendingBreakMatching{false};
    bool bGrappleRanges{false};
};

/**
 * Game-owned, hot-reload-persistent state.
 */
struct State
{
    /** Live only between PlayStart and PlayStop; GetCharacter() is null when no PIE player exists. */
    PhysicsPlayerController playerController;
    DebugMenuState debugMenu;
};
} // Ballance

#endif //WILL_ENGINE_BALLANCE_STATE_H
