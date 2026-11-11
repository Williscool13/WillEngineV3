//
// Created by William on 2025-12-14.
//

#include "game_interface.h"

#include "spdlog/include/spdlog/spdlog.h"

namespace Engine
{

size_t StubGetStateSize()
{
    return 0;
}

void StubStartup(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    SPDLOG_WARN("Game DLL not loaded - stub Startup");
}

void StubLoad(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    SPDLOG_WARN("Game DLL not loaded - stub GameInit");
}

void StubCollect(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemGraph& graph)
{

}

void StubPrepareFrame(Engine::EngineContext* ctx, Engine::EngineState* state)
{

}

void StubDrawGameplayWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{

}

void StubEndFrame(Engine::EngineContext* ctx, Engine::EngineState* state)
{

}

void StubUnload(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    SPDLOG_WARN("Game DLL not loaded - stub Unload");
}

void StubShutdown(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    SPDLOG_WARN("Game DLL not loaded - stub GameShutdown");
}

} // Engine
