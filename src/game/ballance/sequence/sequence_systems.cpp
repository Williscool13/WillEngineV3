//
// Created by William on 2026-11-07.
//

#include "sequence_systems.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <tracy/Tracy.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/containers/arena_fixed_vector.h"
#include "core/math/random.h"
#include "core/time/time_frame.h"
#include "core/types/math.h"
#include "engine/engine_api.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/motion/path_mover_component.h"
#include "engine/components/motion/rotate_in_place_component.h"
#include "engine/components/physics/constraint_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_components.h"
#include "engine/console/console.h"
#include "engine/include/engine_context.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/state.h"
#include "game/ballance/breakable/breakable_component.h"
#include "game/ballance/breakable/breakable_systems.h"
#include "game/ballance/cane/cane_lift_component.h"
#include "game/ballance/checkpoint/checkpoint_component.h"
#include "game/ballance/crusher/crusher_component.h"
#include "game/ballance/launcher/launcher_component.h"
#include "game/ballance/power/power_systems.h"
#include "game/ballance/sequence/sequence_component.h"
#include "physics/physics_world.h"

namespace Ballance
{
float MachineTimeScale(const Engine::SystemRegistry& registry, entt::entity entity)
{
    const auto* timeScale = registry.TryGet<Component::TimeScaleRuntime>(entity);
    return timeScale ? timeScale->scale : 1.0f;
}

static bool IsUnder(const Engine::SystemRegistry& registry, entt::entity entity, entt::entity root)
{
    for (entt::entity e = entity; e != entt::null;) {
        if (e == root) { return true; }
        const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(e);
        e = hierarchy ? hierarchy->parent : entt::null;
    }
    return false;
}

static bool Targets(entt::entity root, bool bWholeScene, const Engine::SystemRegistry& registry, entt::entity entity)
{
    return bWholeScene || (root != entt::null && IsUnder(registry, entity, root));
}

template<typename Machine>
static void SetTimeScale(Engine::SystemRegistry& registry, entt::entity root, bool bWholeScene, float scale)
{
    for (const entt::entity entity : registry.View<Machine>()) {
        if (Targets(root, bWholeScene, registry, entity)) { registry.Set<Component::TimeScaleRuntime>(entity, Component::TimeScaleRuntime{.scale = scale}); }
    }
}

static void SetMachinesTimeScale(Engine::SystemRegistry& registry, entt::entity root, bool bWholeScene, float scale)
{
    SetTimeScale<Component::CrusherComponent>(registry, root, bWholeScene, scale);
    SetTimeScale<Component::CrateFeederComponent>(registry, root, bWholeScene, scale);
    SetTimeScale<Component::CaneLiftComponent>(registry, root, bWholeScene, scale);
    SetTimeScale<Component::ConveyorComponent>(registry, root, bWholeScene, scale);
    SetTimeScale<Component::PathMoverComponent>(registry, root, bWholeScene, scale);
    SetTimeScale<Component::RotateInPlaceComponent>(registry, root, bWholeScene, scale);
}

static float CurrentTimeScale(const Engine::SystemRegistry& registry, entt::entity root, bool bWholeScene)
{
    for (const auto& [entity, timeScale] : registry.View<Component::TimeScaleRuntime>().each()) {
        if (Targets(root, bWholeScene, registry, entity)) { return timeScale.scale; }
    }
    return 1.0f;
}

struct PendingMotion
{
    entt::entity entity;
    Component::TransformComponent transform;
};

using PendingMotions = Core::ArenaFixedVector<PendingMotion>;

static void ApplyMotion(const Engine::SystemRegistry& registry, PendingMotions& pending, entt::entity entity, const Component::SequenceEventComponent& event, float delta)
{
    if (delta == 0.0f) { return; }
    PendingMotion* motion = std::find_if(pending.begin(), pending.end(), [entity](const PendingMotion& m) { return m.entity == entity; });
    if (motion == pending.end()) {
        const auto* current = registry.TryGet<Component::TransformComponent>(entity);
        if (!current) { return; }
        motion = &pending.EmplaceBack(PendingMotion{entity, *current});
    }
    if (event.action == Component::SequenceAction::Move) {
        motion->transform.translation += event.offset * delta;
        return;
    }
    const float degrees = glm::length(event.offset);
    if (degrees <= 1e-4f) { return; }
    motion->transform.rotation = glm::normalize(motion->transform.rotation * glm::angleAxis(glm::radians(degrees * delta), event.offset / degrees));
}

static void BreakUnder(Engine::EngineContext* ctx, Engine::SystemRegistry& registry, entt::entity root, bool bWholeScene)
{
    auto view = registry.View<Component::BreakableComponent>();
    auto due = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), std::max(view.size(), size_t{1}));
    for (const entt::entity entity : view) {
        if (Targets(root, bWholeScene, registry, entity)) { due.PushBack(entity); }
    }
    for (const entt::entity entity : due) {
        Break(ctx, entity, registry);
    }
}

static void Launch(Engine::SystemRegistry& registry, const Component::ConstraintComponent& constraint, entt::entity entity, const Vec3& velocity, float spread)
{
    const auto* runtime = registry.TryGet<Component::ConstraintRuntime>(entity);
    if (constraint.type != Physics::ConstraintType::Fixed || !runtime || runtime->bReleased || !registry.Valid(runtime->entityA) || !registry.Has<Component::PhysicsBodyRuntime>(runtime->entityA)) { return; }
    const auto* frameB = runtime->entityB != entt::null && registry.Valid(runtime->entityB) ? registry.TryGet<Component::WorldTransformRuntime>(runtime->entityB) : nullptr;
    const Quat frame = frameB ? frameB->rotation : Quat{1.0f, 0.0f, 0.0f, 0.0f};
    registry.Set<Component::SetVelocityRequest>(runtime->entityA, Component::SetVelocityRequest{
        .linearVelocity = frame * velocity + Random::InsideUnitSphere() * spread,
        .angularVelocity = Random::InsideUnitSphere() * spread,
    });
}

static void ReleaseUnder(Engine::SystemRegistry& registry, entt::entity root, bool bWholeScene, const Vec3& launch, float spread)
{
    for (const auto& [entity, constraint] : registry.View<Component::ConstraintComponent>().each()) {
        if (!Targets(root, bWholeScene, registry, entity)) { continue; }
        if (launch != Vec3(0.0f) || spread > 0.0f) { Launch(registry, constraint, entity, launch, spread); }
        registry.Set<Component::ConstraintReleaseRequest>(entity);
    }
}

static uint64_t ProgressFlags(const Engine::SystemRegistry& registry)
{
    for (const entt::entity entity : registry.View<Component::ProgressComponent>()) {
        const auto* run = registry.TryGet<Component::ProgressRuntime>(entity);
        return run ? run->flags : 0;
    }
    return 0;
}

static void SetProgressFlag(Engine::SystemRegistry& registry, uint32_t flag)
{
    if (flag >= Component::ProgressComponent::MAX_FLAGS) { return; }
    for (const entt::entity entity : registry.View<Component::ProgressComponent>()) {
        const auto* run = registry.TryGet<Component::ProgressRuntime>(entity);
        registry.Set<Component::ProgressRuntime>(entity, Component::ProgressRuntime{.flags = (run ? run->flags : 0) | (uint64_t{1} << flag)});
        return;
    }
}

static float Ease(const Component::SequenceEventComponent& event, float f)
{
    if (event.action == Component::SequenceAction::TimeScale) { return 1.0f - (1.0f - f) * (1.0f - f); }
    switch (event.ease) {
        case Component::SequenceEase::In:
            return f * f;
        case Component::SequenceEase::Out:
            return 1.0f - (1.0f - f) * (1.0f - f);
        case Component::SequenceEase::Linear:
            return f;
        case Component::SequenceEase::Smooth:
            break;
    }
    return f * f * (3.0f - 2.0f * f);
}

static bool Step(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, PendingMotions& pending, const Component::SequenceEventComponent& event, Component::SequenceEventRuntime& run, float time, bool bFirst)
{
    const bool bWholeScene = !event.target.stableId.IsValid();
    const entt::entity target = bWholeScene ? entt::null : event.target.Get(state, registry);
    const float f = event.duration > 0.0f ? glm::clamp((time - event.time) / event.duration, 0.0f, 1.0f) : 1.0f;
    const float eased = Ease(event, f);

    switch (event.action) {
        case Component::SequenceAction::TimeScale:
            if (bFirst) { run.from = CurrentTimeScale(registry, target, bWholeScene); }
            SetMachinesTimeScale(registry, target, bWholeScene, glm::mix(run.from, event.value, eased));
            break;
        case Component::SequenceAction::Move:
        case Component::SequenceAction::Rotate:
            if (target != entt::null) { ApplyMotion(registry, pending, target, event, eased - run.applied); }
            run.applied = eased;
            break;
        case Component::SequenceAction::Break:
            BreakUnder(ctx, registry, target, bWholeScene);
            break;
        case Component::SequenceAction::Checkpoint:
            if (const auto* checkpoint = target != entt::null ? registry.TryGet<Component::CheckpointComponent>(target) : nullptr) {
                state->scene.currentCheckpointId = checkpoint->checkpointId;
                state->scene.currentCheckpointPriority = checkpoint->priority;
            }
            break;
        case Component::SequenceAction::Play:
            if (target != entt::null && registry.Has<Component::SequenceComponent>(target)) { registry.Set<Component::SequencePlayRequest>(target); }
            break;
        case Component::SequenceAction::Power:
            SetPowered(registry, target, event.value > 0.5f);
            break;
        case Component::SequenceAction::Release:
            ReleaseUnder(registry, target, bWholeScene, event.offset, event.value);
            break;
        case Component::SequenceAction::Flag:
            SetProgressFlag(registry, event.flag);
            break;
        case Component::SequenceAction::Aim:
            if (target != entt::null && registry.Has<Component::CannonComponent>(target)) { registry.Set<Component::CannonAimRequest>(target, Component::CannonAimRequest{.tilt = event.value}); }
            break;
    }
    return f >= 1.0f;
}

static entt::entity FindBallEntity(Engine::EngineContext* ctx)
{
    const PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    return character ? character->GetEntity() : entt::null;
}

static void Start(Engine::SystemRegistry& registry, entt::entity sequence, Component::SequenceRuntime& run)
{
    run = {.bPlaying = true, .bPlayed = true, .time = 0.0f};
    for (const auto& [event, eventDesc, hierarchy] : registry.View<Component::SequenceEventComponent, Component::HierarchyComponent>().each()) {
        if (hierarchy.parent == sequence) { registry.Remove<Component::SequenceEventRuntime>(event); }
    }
}

static uint32_t CountBreakableUnder(const Engine::SystemRegistry& registry, entt::entity root)
{
    uint32_t count = 0;
    for (const entt::entity entity : registry.View<Component::BreakableComponent>()) {
        if (IsUnder(registry, entity, root)) { ++count; }
    }
    return count;
}

static bool IsWatchCleared(const Engine::SystemRegistry& registry, const Component::SequenceComponent& desc, Component::SequenceRuntime& run, entt::entity root)
{
    if (root == entt::null) { return false; }
    const uint32_t count = CountBreakableUnder(registry, root);
    const bool bCleared = desc.watchBreaks > 0 ? count + desc.watchBreaks <= run.watchPeak : count == 0;
    run.watchPeak = std::max(run.watchPeak, count);
    return bCleared;
}

void UpdateSequences(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::SequenceComponent, Component::WorldTransformRuntime>();
    if (view.size_hint() == 0) { return; }

    const float dt = state->timeFrame->deltaTime;
    const auto* ballBody = Component::FindBody(registry, FindBallEntity(ctx));
    const bool bBall = ballBody != nullptr;
    const Vec3 ball = bBall ? registry.Service<Physics::PhysicsWorld>().GetCenterOfMassPosition(ballBody->bodyID) : Vec3(0.0f);
    const Vec3 ballVelocity = bBall ? registry.Service<Physics::PhysicsWorld>().GetLinearVelocity(ballBody->bodyID) : Vec3(0.0f);
    auto eventView = registry.View<Component::SequenceEventComponent, Component::HierarchyComponent>();
    auto pending = PendingMotions(&ctx->gameplayArena.Get(), std::max(eventView.size_hint(), size_t{1}));
    const uint64_t flags = ProgressFlags(registry);

    for (const auto& [sequence, desc, world] : view.each()) {
        Component::SequenceRuntime* existing = registry.TryGetMut<Component::SequenceRuntime>(sequence);
        Component::SequenceRuntime added{};
        Component::SequenceRuntime& run = existing ? *existing : added;

        const bool bRequested = registry.Has<Component::SequencePlayRequest>(sequence);
        if (bRequested) { registry.Remove<Component::SequencePlayRequest>(sequence); }
        const bool bCanStart = !run.bPlaying && !(desc.bOnce && run.bPlayed);
        const bool bTriggered = bBall && glm::any(glm::greaterThan(desc.triggerHalfExtents, Vec3(0.0f)))
                                && glm::all(glm::lessThanEqual(glm::abs(Vec3(glm::inverse(Component::GetMatrix(world)) * Vec4(ball, 1.0f))), desc.triggerHalfExtents))
                                && (desc.minPressSpeed <= 0.0f || glm::dot(ballVelocity, world.rotation * Vec3(0.0f, -1.0f, 0.0f)) >= desc.minPressSpeed);
        const bool bCleared = bCanStart && desc.watch.stableId.IsValid() && IsWatchCleared(registry, desc, run, desc.watch.Get(state, registry));
        const bool bFlagged = desc.watchFlag >= 0 && desc.watchFlag < static_cast<int32_t>(Component::ProgressComponent::MAX_FLAGS) && (flags >> desc.watchFlag & 1) != 0;
        const bool bStart = (bRequested && !run.bPlaying) || ((bTriggered || bCleared || bFlagged) && bCanStart);
        if (bStart) { Start(registry, sequence, run); }

        // Start's removals are deferred to the end of this system, so a replay would still see last run's finished events.
        if (run.bPlaying && !bStart) {
            run.time += dt;
            bool bAllDone = true;
            for (const auto& [event, eventDesc, hierarchy] : eventView.each()) {
                if (hierarchy.parent != sequence) { continue; }
                Component::SequenceEventRuntime* eventExisting = registry.TryGetMut<Component::SequenceEventRuntime>(event);
                if (eventExisting && eventExisting->bDone) { continue; }
                if (run.time < eventDesc.time) {
                    bAllDone = false;
                    continue;
                }
                Component::SequenceEventRuntime eventAdded{};
                Component::SequenceEventRuntime& eventRun = eventExisting ? *eventExisting : eventAdded;
                eventRun.bDone = Step(ctx, state, registry, pending, eventDesc, eventRun, run.time, !eventExisting);
                bAllDone = bAllDone && eventRun.bDone;
                if (!eventExisting) { registry.Set<Component::SequenceEventRuntime>(event, eventAdded); }
            }
            run.bPlaying = !bAllDone;
        }
        if (!existing) { registry.Set<Component::SequenceRuntime>(sequence, added); }
    }

    for (const PendingMotion& motion : pending) {
        registry.Set<Component::TransformComponent>(motion.entity, motion.transform);
        registry.Set<Component::DirtyTransformRequest>(motion.entity);
        registry.Set<Component::SaveTransformFlag>(motion.entity);
    }
}

static void PlaySequence(Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/b.seq"};
    Core::InlineString<128> wanted;
    for (size_t i = 1; i < args.Size(); ++i) {
        wanted = i == 1 ? Core::InlineString<128>(args[i]) : Core::InlineString<128>::Format("%s %s", wanted.c_str(), args[i]);
    }
    for (const auto& [entity, sequence, name] : registry.View<Component::SequenceComponent, Component::NameComponent>().each()) {
        if (args.Size() < 2) {
            const auto* run = registry.TryGet<Component::SequenceRuntime>(entity);
            Engine::Console::Print(state, Core::InlineString<192>::Format("  %s%s", name.name.c_str(), run && run->bPlaying ? " (playing)" : "").c_str());
        }
        else if (std::strcmp(name.name.c_str(), wanted.c_str()) == 0) {
            if (!Engine::IsRunning(state)) {
                Engine::Console::Print(state, "  b.seq: needs play or simulate");
                return;
            }
            registry.Set<Component::SequencePlayRequest>(entity);
            Engine::Console::Print(state, Core::InlineString<192>::Format("  playing %s", wanted.c_str()).c_str());
            return;
        }
    }
    if (args.Size() >= 2) { Engine::Console::Print(state, Core::InlineString<192>::Format("  no sequence named %s", wanted.c_str()).c_str()); }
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
    const uint64_t flags = ProgressFlags(registry);
    for (const auto& [entity, progress] : registry.View<Component::ProgressComponent>().each()) {
        for (uint32_t i = 0; i < Component::ProgressComponent::MAX_FLAGS; ++i) {
            const bool bSet = (flags >> i & 1) != 0;
            if (!bSet && i >= progress.flagNames.Size()) { continue; }
            Engine::Console::Print(state, Core::InlineString<192>::Format("  %2u %s %s", i, bSet ? "[x]" : "[ ]", i < progress.flagNames.Size() ? progress.flagNames[i].c_str() : "").c_str());
        }
        return;
    }
    Engine::Console::Print(state, "  no ProgressComponent in the scene");
}

void RegisterSequenceCommands(Engine::EngineState* state)
{
    Engine::Console::Register(state, Engine::Origin::Game, "b.flags", "`b.flags` lists progress flags; `b.flags <n>` sets one (play or simulate)", &ProgressCommand);
    Engine::Console::Register(state, Engine::Origin::Game, "b.seq", "`b.seq` lists sequences; `b.seq <name>` plays one (play or simulate)", &PlaySequence);
}
} // Ballance
