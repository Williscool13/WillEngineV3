//
// Created by William on 2026-09-05.
//

#include "ballance.h"

#include <cstdlib>

#include <glm/glm.hpp>

#include "engine/asset_manager.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/components/camera_components.h"
#include "engine/components/common_components.h"
#include "engine/components/component_registration.h"
#include "engine/components/core_components.h"
#include "engine/components/physics/constraint_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/physics_components.h"
#include "engine/components/render/procedural_mesh_component.h"
#include "engine/components/render/spline_mesh_component.h"
#include "engine/components/render_components.h"
#include "engine/components/render/light_components.h"
#include "engine/resources/light/tri_light_store.h"
#include "engine/resources/model/instance_store.h"
#include "engine/components/motion/path_mover_component.h"
#include "engine/components/motion/rotate_in_place_component.h"
#include "engine/systems/system_graph.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/state.h"
#include "engine/console/console.h"
#include "game/ballance/breakable/breakable_component.h"
#include "game/ballance/breakable/breakable_systems.h"
#include "game/ballance/cane/cane_lift_component.h"
#include "game/ballance/cane/cane_lift_systems.h"
#include "game/ballance/checkpoint/checkpoint_component.h"
#include "game/ballance/checkpoint/checkpoint_systems.h"
#include "game/ballance/checkpoint/death_zone_component.h"
#include "game/ballance/checkpoint/player_spawn_component.h"
#include "game/ballance/crusher/crusher_component.h"
#include "game/ballance/crusher/crusher_systems.h"
#include "game/ballance/culler/culler_component.h"
#include "game/ballance/culler/culler_systems.h"
#include "game/ballance/debug/debug_components.h"
#include "game/ballance/debug/debug_system.h"
#include "game/ballance/launcher/launcher_component.h"
#include "game/ballance/player/ball_control_component.h"
#include "game/ballance/launcher/launcher_systems.h"
#include "game/ballance/lava/lava_component.h"
#include "game/ballance/lava/lava_systems.h"
#include "game/ballance/power/power_component.h"
#include "game/ballance/power/power_systems.h"
#include "engine/components/physics/rope_component.h"
#include "game/ballance/grapple/grapple_component.h"
#include "game/ballance/grapple/grapple_systems.h"
#include "game/ballance/powerup/powerup_component.h"
#include "game/ballance/powerup/powerup_systems.h"
#include "game/ballance/progress/progress_component.h"
#include "game/ballance/progress/progress_systems.h"
#include "game/ballance/sequence/sequence_component.h"
#include "game/ballance/sequence/sequence_systems.h"
#include "physics/physics_world.h"

namespace Ballance
{
void RegisterComponents(Engine::ComponentRegistry& componentRegistry)
{
    Engine::RegisterComponent<Component::MotionBlurMovementComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::AntiGravityTag>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::FloorTag>(componentRegistry, Engine::Origin::Game, false, false);

    Engine::RegisterComponent<Component::CheckpointComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::DeathZoneTag>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::PlayerSpawnComponent>(componentRegistry, Engine::Origin::Game, false, false);

    Engine::RegisterComponent<Component::BreakableComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::SelfDestructComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::DebrisBurstComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::ShatterOnContactTag>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::ImpactTriggerComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::BreakOnImpactComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::DentOnImpactComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::ShatterOnImpactComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::ShardTag>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::CrusherComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::ThroatValveComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::CrateFeederComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::CullerComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::LavaComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::CaneLiftComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::CaneCartComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::PistonComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::TurretComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::TurretZoneComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::CannonComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::BallControlComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::SequenceComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::SequenceEventComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::ProgressComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::PowerGroupComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::IndicatorComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::PowerRadioTag>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::LightStyleComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::PowerupComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::GrapplePointComponent>(componentRegistry, Engine::Origin::Game, false, false);
    Engine::RegisterComponent<Component::GrappleHookEndComponent>(componentRegistry, Engine::Origin::Game, false, false);

    Engine::RegisterRuntimeState<Component::CrusherRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::ThroatValveRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::CrateFeederRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::SelfDestructRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::DebrisBurstRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::DebrisRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::ImpactTriggerRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::ImpactRequest>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::CaneLiftRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::CaneCartRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::PistonRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::CannonRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::TurretRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::CannonAimRequest>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::ShardSleepRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::DissolvingRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::DissolveKeepTag>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::DissolvedFlag>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::SequenceRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::SequenceEventRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::SequencePlayRequest>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::ProgressRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::PowerGroupRuntime>(componentRegistry, Engine::Origin::Game);
    Engine::RegisterRuntimeState<Component::LightStyleRuntime>(componentRegistry, Engine::Origin::Game);
}

void RegisterCommands(Engine::EngineState* state)
{
    RegisterBreakableCommands(state);
    RegisterCrusherCommands(state);
    RegisterSequenceCommands(state);
    RegisterProgressCommands(state);
    Engine::Console::Register(state, Engine::Origin::Game, "b.airjumps", "`b.airjumps <n>` unlocks n midair jumps until Play stops", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
        if (!character) {
            Engine::Console::Print(state, "  not playing");
            return;
        }
        if (args.Size() > 1) {
            character->SetAirJumps(static_cast<uint32_t>(std::strtoul(args[1], nullptr, 10)));
        }
        Engine::Console::Print(state, Core::InlineString<64>::Format("  air jumps %u", character->GetAirJumps()).c_str());
    });
    Engine::Console::Register(state, Engine::Origin::Game, "b.ball", "`b.ball x y z [vx vy vz]` puts the ball at a world position, optionally moving (play)", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*> args) {
        PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
        if (!character || args.Size() < 4) {
            Engine::Console::Print(state, "  b.ball x y z [vx vy vz], in play");
            return;
        }
        Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/b.ball"};
        const entt::entity ball = character->GetEntity();
        const auto arg = [&](size_t i) { return i < args.Size() ? std::strtof(args[i], nullptr) : 0.0f; };
        registry.GetMut<Component::TransformComponent>(ball).translation = Vec3(arg(1), arg(2), arg(3));
        registry.Set<Component::TeleportPhysicsTransformRequest>(ball);
        registry.Set<Component::SetVelocityRequest>(ball, Component::SetVelocityRequest{.linearVelocity = Vec3(arg(4), arg(5), arg(6))});
    });
    Engine::Console::Register(state, Engine::Origin::Game, "b.grapple", "`b.grapple` unlocks the grapple and presses Grapple once (play)", [](Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>) {
        PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
        if (!character) {
            Engine::Console::Print(state, "  b.grapple, in play");
            return;
        }
        character->GetGrapple().bUnlocked = true;
        character->GetGrapple().bPressQueued = true;
    });
}

void ConnectObservers(Engine::Registry& registry)
{
    ConnectCheckpointObservers(registry);
    ConnectBreakableObservers(registry);
}

void DisconnectObservers(Engine::Registry& registry)
{
    DisconnectCheckpointObservers(registry);
    DisconnectBreakableObservers(registry);
}

void CollectSystems(Engine::SystemGraph& graph)
{
    graph.Add("Ballance/AcquireBreakableAssets",
        &AcquireBreakableAssets,
        Engine::Access<
            Engine::Reads<Component::BreakableComponent>,
            Engine::Writes<Component::BreakableRuntime>>());
    graph.Add("Ballance/UpdateSelfDestruct",
        &UpdateSelfDestruct,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::BreakableComponent, Component::BreakableRuntime, Component::ProceduralMeshComponent>,
            Engine::Writes<Component::SelfDestructComponent, Component::SelfDestructRuntime>>());
    graph.Add("Ballance/ShatterOnContact",
        &ShatterOnContact,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::ShatterOnContactTag, Component::BreakableComponent, Component::BreakableRuntime, Component::ProceduralMeshComponent, Engine::ContactIndex>>());
    graph.Add("Ballance/UpdateImpactTriggers",
        &UpdateImpactTriggers,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::ImpactTriggerComponent, Component::ConstraintRuntime, Component::PhysicsBodyRuntime, Physics::PhysicsWorld, Engine::ContactIndex>,
            Engine::Writes<Component::ImpactTriggerRuntime, Component::ImpactRequest>>());
    graph.Add("Ballance/LightsOutOnLanding",
        &LightsOutOnLanding,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::HierarchyComponent, Component::PhysicsBodyRuntime, Physics::PhysicsWorld, Engine::ContactIndex>,
            Engine::DeferredWrites<Component::DirtyLightRequest>,
            Engine::Writes<Component::AreaLightRuntime, Component::SphereLightRuntime>>());
    graph.Add("Ballance/BreakOnImpact",
        &BreakOnImpact,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::BreakOnImpactComponent, Component::ImpactRequest, Component::ConstraintComponent, Component::HierarchyComponent, Component::BreakableComponent, Component::BreakableRuntime, Component::ProceduralMeshComponent>,
            Engine::Writes<Component::ConstraintReleaseRequest>,
            Engine::After<&UpdateImpactTriggers>>());
    graph.Add("Ballance/DentOnImpact",
        &DentOnImpact,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::DentOnImpactComponent, Component::ImpactRequest, Component::SplineMeshComponent, Component::WorldTransformRuntime>,
            Engine::Writes<Component::SplineDentRuntime, Component::SplineMeshLoadingFlag, Component::SplineMeshLoadRequest>,
            Engine::After<&UpdateImpactTriggers>>());
    graph.Add("Ballance/ShatterOnImpact",
        &ShatterOnImpact,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::ShatterOnImpactComponent, Component::ImpactRequest>,
            Engine::After<&UpdateImpactTriggers>>());
    graph.Add("Ballance/BallImpactBreaks",
        &BallImpactBreaks,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::BreakableComponent, Component::BreakableRuntime, Component::ProceduralMeshComponent, Component::GrappleLaunchRuntime, Component::PhysicsBodyRuntime, Physics::PhysicsWorld, PhysicsPlayerController, Engine::ContactIndex>>());
    graph.Add("Ballance/UpdateThroatValves",
        &UpdateThroatValves,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::ThroatValveComponent, Component::ShardTag, Component::PhysicsBodyRuntime, Physics::PhysicsWorld>,
            Engine::Writes<Component::ThroatValveRuntime>>());
    graph.Add("Ballance/UpdateCrateFeeders",
        &UpdateCrateFeeders,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::CrateFeederComponent, Component::ThroatValveRuntime, Component::BreakableComponent, Component::WorldTransformRuntime, Component::TimeScaleRuntime>,
            Engine::Writes<Component::CrateFeederRuntime>>());
    graph.Add("Ballance/UpdateCrushers",
        &UpdateCrushers,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::CrusherComponent, Component::ThroatValveRuntime, Component::BreakableComponent, Component::BreakableRuntime, Component::ProceduralMeshComponent, Component::PhysicsBodyRuntime, Component::HierarchyComponent, Component::WorldTransformRuntime, Component::NameComponent, Component::ConveyorComponent, Component::TimeScaleRuntime, Physics::PhysicsWorld>,
            Engine::DeferredWrites<Component::TransformComponent, Component::DirtyTransformRequest, Component::SaveTransformFlag>,
            Engine::Writes<Component::CrusherRuntime, Component::ConveyorHaltedFlag>>());
    graph.Add("Ballance/UpdateLaunchers",
        &UpdateLaunchers,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::PistonComponent, Component::PowerGroupComponent, Component::PowerGroupRuntime, Component::HierarchyComponent, Component::TurretComponent, Component::TurretZoneComponent, Component::CannonComponent, Component::PhysicsBodyDesc, Component::PhysicsMotionOverrideRuntime, Component::PhysicsBodyRuntime, Component::WorldTransformRuntime, Physics::PhysicsWorld, PhysicsPlayerController, Engine::ContactIndex>,
            Engine::DeferredWrites<Component::TransformComponent, Component::DirtyTransformRequest, Component::SaveTransformFlag>,
            Engine::Writes<Component::PistonRuntime, Component::CannonRuntime, Component::TurretRuntime, Component::CannonAimRequest, Component::SetVelocityRequest, Component::TeleportPhysicsTransformRequest>>());
    graph.Add("Ballance/InitProgress",
        &InitProgress,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::ProgressComponent>,
            Engine::Writes<Component::ProgressRuntime>>());
    graph.Add("Ballance/UpdateSequences",
        &UpdateSequences,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::SequenceComponent, Component::SequenceEventComponent, Component::HierarchyComponent, Component::WorldTransformRuntime, Component::CheckpointComponent, Component::BreakableComponent, Component::BreakableRuntime, Component::ProceduralMeshComponent,
                Component::PhysicsBodyRuntime, Component::CrusherComponent, Component::CrateFeederComponent, Component::CaneLiftComponent, Component::ConveyorComponent, Component::PathMoverComponent, Component::RotateInPlaceComponent,
                Component::PowerGroupComponent, Component::PowerRadioTag, Component::ConstraintComponent, Component::ConstraintRuntime, Component::CannonComponent, Component::DebrisBurstComponent, Component::ProgressComponent, Component::ImpactTriggerComponent, Physics::PhysicsWorld, PhysicsPlayerController, Engine::ContactIndex>,
            Engine::DeferredWrites<Component::TransformComponent, Component::DirtyTransformRequest, Component::SaveTransformFlag>,
            Engine::Writes<Component::SequenceRuntime, Component::SequenceEventRuntime, Component::DebrisBurstRuntime, Component::SequencePlayRequest, Component::ProgressRuntime, Component::TimeScaleRuntime, Component::PowerGroupRuntime,
                Component::ConstraintReleaseRequest, Component::SetVelocityRequest, Component::CannonAimRequest, Component::ImpactTriggerRuntime, Engine::SceneState>>());
    graph.Add("Ballance/UpdateIndicators",
        &UpdateIndicators,
        Engine::SystemWhen::Running,
        Engine::Access<
            Engine::Reads<Component::IndicatorComponent, Component::PowerGroupComponent, Component::PowerGroupRuntime, Component::HierarchyComponent, Component::RenderFlagsComponent,
                Component::MeshRuntime, Component::TransformComponent, Component::PhysicsBodyDesc, Component::LightStyleComponent>,
            Engine::DeferredWrites<Component::DirtyLightRequest>,
            Engine::Writes<Component::RenderFlagsRuntime, Component::AreaLightRuntime, Component::SphereLightRuntime, Component::LightStyleRuntime, Engine::InstanceStore, Engine::TriLightStore>>());
    graph.Add("Ballance/LavaContacts",
        &LavaContacts,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::LavaComponent, Component::PhysicsBodyDesc, Component::PhysicsMotionOverrideRuntime, Component::PhysicsBodyRuntime, Component::WorldTransformRuntime, Physics::PhysicsWorld, PhysicsPlayerController, Engine::ContactIndex>>());
    graph.Add("Ballance/UpdateCuller",
        &UpdateCuller,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::CullerComponent, Component::ShardTag, Component::PhysicsBodyDesc, Component::PhysicsMotionOverrideRuntime, Component::PhysicsBodyRuntime, Component::WorldTransformRuntime, Component::NameComponent, Physics::PhysicsWorld, PhysicsPlayerController>,
            Engine::Writes<Component::ShardSleepRuntime>>());
    graph.Add("Ballance/UpdateDissolving",
        &UpdateDissolving,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::HierarchyComponent, Component::DissolveKeepTag>,
            Engine::DeferredWrites<Component::TransformComponent, Component::DirtyTransformRequest>,
            Engine::Writes<Component::DissolvingRuntime, Component::DissolvedFlag>>());
    graph.Add("Ballance/UpdateCaneLifts",
        &UpdateCaneLifts,
        Engine::SystemWhen::WorldRunning,
        Engine::Access<
            Engine::Reads<Component::CaneLiftComponent, Component::CaneCartComponent, Component::PathMoverComponent, Component::PhysicsBodyDesc, Component::PhysicsBodyRuntime, Component::TimeScaleRuntime, Physics::PhysicsWorld>,
            Engine::DeferredWrites<Component::TransformComponent, Component::DirtyTransformRequest>,
            Engine::Writes<Component::CaneCartRuntime, Component::CaneLiftRuntime, Component::DissolveKeepTag, Component::DissolvedFlag, Component::PathMoverRuntime, Component::MovingKinematicFlag, Component::DirtyKinematicPhysicsTransformRequest, Component::PhysicsMotionOverrideRuntime, Component::DynamicPhysicsBodyRuntime, Component::SetVelocityRequest>>());

    graph.Add("Ballance/DebugProcessPhysicsCollisions",
        &DebugProcessPhysicsCollisions,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::FloorTag, Engine::ContactIndex>,
            Engine::Writes<Component::AntiGravityTag>>());
    graph.Add("Ballance/DebugApplyGroundForces",
        &DebugApplyGroundForces,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::AntiGravityTag, Component::PhysicsBodyRuntime, Physics::PhysicsWorld>>());
    graph.Add("Ballance/CheckpointUpdate",
        &CheckpointUpdate,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::CheckpointComponent, Engine::ContactIndex>,
            Engine::Writes<Engine::SceneState>>());
    graph.Add("Ballance/CollectPowerups",
        &CollectPowerups,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::PowerupComponent, Component::HierarchyComponent, Component::ProgressComponent, Engine::ContactIndex>,
            Engine::Writes<Component::ProgressRuntime, PhysicsPlayerController>>());
    graph.Add("Ballance/UpdateGrapple",
        &UpdateGrapple,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::GrapplePointComponent, Component::GameCameraTag, Component::CameraRuntime, Component::HierarchyComponent, Component::RenderFlagsComponent, Component::PhysicsBodyRuntime, Component::DynamicPhysicsBodyRuntime,
                Component::MeshRuntime, Component::PhysicsBodyDesc, Component::GrappleHookEndComponent>,
            Engine::Writes<Component::TransformComponent, Component::DirtyTransformRequest, Component::GrappleLaunchRuntime, Component::RopeSpanRuntime, Component::RenderFlagsRuntime, Engine::InstanceStore, Engine::TriLightStore, Physics::PhysicsWorld, PhysicsPlayerController>>());
    graph.Add("Ballance/DeathZoneUpdate",
        &DeathZoneUpdate,
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::DeathZoneTag, Component::CheckpointComponent, PhysicsPlayerController, Engine::SceneState, Engine::ContactIndex>,
            Engine::Writes<Component::TransformComponent, Component::TeleportPhysicsTransformRequest, Component::SetVelocityRequest, Engine::FrameRequests>>());
    graph.Add("Ballance/PlayerControllerUpdate",
        [](Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry) {
            PhysicsPlayerController& playerController = ctx->GetGameState<State>()->playerController;
            if (playerController.GetCharacter()) {
                playerController.Update(ctx, state, registry);
            }
        },
        Engine::SystemWhen::Gameplay,
        Engine::Access<
            Engine::Reads<Component::GameCameraTag, Component::BallControlComponent, Component::PhysicsBodyDesc, Component::PhysicsBodyRuntime, Component::DynamicPhysicsBodyRuntime, Physics::PhysicsWorld,
                Component::HierarchyComponent, Component::RenderFlagsComponent, Component::MeshRuntime, Engine::ContactIndex>,
            Engine::Writes<Component::CameraRuntime, Component::TransformComponent, Component::SetVelocityRequest, Component::RenderFlagsRuntime, Engine::InstanceStore, Engine::TriLightStore,
                PhysicsPlayerController>>());

    graph.Add("Ballance/UpdateDebrisBursts",
        &UpdateDebrisBursts,
        Engine::SystemWhen::WorldRunning,
        Engine::AccessSet::EXCLUSIVE);

    graph.Add("Ballance/DebugUpdate",
        &DebugUpdate,
        Engine::AccessSet::EXCLUSIVE);
}

void PrepareFrame(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
#ifdef WDEBUG
    DebugRender(ctx, state, registry);
    DrawSelectedLaunchers(ctx, state, registry);
    DrawGrappleRanges(ctx, state, registry);
#if !WILL_EDITOR
    DrawDebugMenu(ctx, state, registry);
#endif
#endif
}

void PlayStart(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Lifecycle/PlayStart"};
    glm::vec3 spawnPosition{0.0f, 3.0f, 0.0f};
    int32_t bestPriority = INT32_MIN;
    auto spawnView = registry.View<Component::PlayerSpawnComponent, Component::TransformComponent>();
    for (auto entity : spawnView) {
        auto& spawn = spawnView.get<Component::PlayerSpawnComponent>(entity);
        if (spawn.priority > bestPriority) {
            bestPriority = spawn.priority;
            spawnPosition = spawnView.get<Component::TransformComponent>(entity).translation + spawn.offset;
        }
    }

    ctx->GetGameState<State>()->playerController.Initialize(state, ctx, spawnPosition, registry);
}

void PlayStop(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Lifecycle/PlayStop"};
    PhysicsPlayerController& playerController = ctx->GetGameState<State>()->playerController;
    if (playerController.GetCharacter()) {
        playerController.Shutdown(&registry.Service<Physics::PhysicsWorld>(), registry);
    }
}
} // Ballance
