//
// Created by William on 2026-10-19.
//

#ifndef WILL_ENGINE_GAME_BUILD_H
#define WILL_ENGINE_GAME_BUILD_H

#include <chrono>
#include <cstdint>

#include "core/containers/vector.h"
#include "platform/child_process.h"

namespace Engine
{
struct EngineContext;
struct EngineState;

enum class BuildTarget : uint8_t { Game, Shaders };

/**
 * Rebuilds game.dll (or the shader target) in the build tree this editor was built from, holding the DLL watcher's reload until a game build ends.
 * An engine change cannot slip in: the running editor holds engine-runtime.dll, so a build that must relink it fails.
 * Shaders hot-reload on their own once their .spv files land.
 */
struct GameBuild
{
    bool bBuilding{false};
    BuildTarget target{BuildTarget::Game};
    /** First build only: runs vcvars64.bat once and keeps its environment, so later builds skip its ~1 s. */
    bool bCapturingEnvironment{false};
    Core::Vector<char> environment;
    bool bEngineLocked{false};

    Platform::ChildProcess process;
    Core::Vector<char> pending;
    std::chrono::steady_clock::time_point startTime{};
};

void RegisterGameBuildCommands(EngineState* state, GameBuild* build);

/** Called by the DLL watcher before it reloads; true means skip this reload. */
bool HoldGameReload(const GameBuild& build);

/**
 * Forwards build output to the console; call once a frame.
 * @return true when the build succeeded and game.dll should reload now
 */
bool PollGameBuild(EngineContext* ctx, EngineState* state, GameBuild& build);
}

#endif //WILL_ENGINE_GAME_BUILD_H
