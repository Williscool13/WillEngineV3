//
// Created by William on 2026-12-11.
//

#include "progress_systems.h"

#include <cstdlib>

#include "engine/engine_api.h"
#include "engine/console/console.h"
#include "engine/core/registry.h"
#include "engine/include/engine_context.h"
#include "game/ballance/progress/progress_component.h"

namespace Ballance
{
uint64_t GetProgressFlags(const Engine::SystemRegistry& registry)
{
    for (const entt::entity entity : registry.View<Component::ProgressComponent>()) {
        const auto* run = registry.TryGet<Component::ProgressRuntime>(entity);
        return run ? run->flags : 0;
    }
    return 0;
}

bool IsProgressFlagSet(uint64_t flags, int32_t flag)
{
    return flag >= 0 && flag < static_cast<int32_t>(Component::ProgressComponent::MAX_FLAGS) && (flags >> flag & 1) != 0;
}

void SetProgressFlag(Engine::SystemRegistry& registry, uint32_t flag)
{
    if (flag >= Component::ProgressComponent::MAX_FLAGS) { return; }
    for (const entt::entity entity : registry.View<Component::ProgressComponent>()) {
        const auto* run = registry.TryGet<Component::ProgressRuntime>(entity);
        registry.Set<Component::ProgressRuntime>(entity, Component::ProgressRuntime{.flags = (run ? run->flags : 0) | (uint64_t{1} << flag)});
        return;
    }
}

void InitProgress(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    for (const auto& [entity, progress] : registry.View<Component::ProgressComponent>().each()) {
        if (registry.Has<Component::ProgressRuntime>(entity)) { return; }
        uint64_t flags = 0;
#if WILL_EDITOR
        for (uint32_t i = 0; i < progress.flags.Size(); ++i) {
            if (progress.flags[i].bStartSet) { flags |= uint64_t{1} << i; }
        }
#endif
        registry.Set<Component::ProgressRuntime>(entity, Component::ProgressRuntime{.flags = flags});
        return;
    }
}

static void ProgressCommand(Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/b.flags"};
    if (args.Size() >= 2) {
        if (!Engine::IsRunning(state)) {
            Engine::Console::Print(state, "  b.flags: needs play or simulate");
            return;
        }
        SetProgressFlag(registry, static_cast<uint32_t>(std::atoi(args[1])));
    }
    const uint64_t flags = GetProgressFlags(registry);
    for (const auto& [entity, progress] : registry.View<Component::ProgressComponent>().each()) {
        for (uint32_t i = 0; i < Component::ProgressComponent::MAX_FLAGS; ++i) {
            const bool bSet = (flags >> i & 1) != 0;
            if (!bSet && i >= progress.flags.Size()) { continue; }
            Engine::Console::Print(state, Core::InlineString<192>::Format("  %2u %s %s", i, bSet ? "[x]" : "[ ]", i < progress.flags.Size() ? progress.flags[i].name.c_str() : "").c_str());
        }
        return;
    }
    Engine::Console::Print(state, "  no ProgressComponent in the scene");
}

void RegisterProgressCommands(Engine::EngineState* state)
{
    Engine::Console::Register(state, Engine::Origin::Game, "b.flags", "`b.flags` lists progress flags; `b.flags <n>` sets one (play or simulate)", &ProgressCommand);
}
}
