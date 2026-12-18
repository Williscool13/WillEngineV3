//
// Created by William on 2026-10-17.
//

#include "breakable_systems.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>

#include <tracy/Tracy.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/constants.hpp>

#include "core/containers/arena_fixed_vector.h"
#include "core/time/time_frame.h"
#include "engine/asset_manager.h"
#include "engine/components/camera_components.h"
#include "engine/console/console.h"
#include "engine/engine_api.h"
#include "engine/components/common_components.h"
#include "engine/components/physics/constraint_component.h"
#include "engine/components/physics/physics_body_component.h"
#include "engine/components/physics/physics_body_desc.h"
#include "engine/components/physics/physics_components.h"
#include "engine/components/render/static_mesh_component.h"
#include "engine/components/render/light_components.h"
#include "engine/components/render/procedural_mesh_component.h"
#include "engine/components/render/spline_mesh_component.h"
#include "engine/components/render_components.h"
#include "engine/include/engine_context.h"
#include "assets/resources/physics/physics_collider_asset.h"
#include "assets/resources/model/spline_shards.h"
#include "engine/systems/command_queue.h"
#include "engine/systems/constraint_system.h"
#include "engine/systems/scene_system.h"
#include "game/ballance/lava/lava_component.h"
#include "platform/file_utils.h"
#include "game/ballance/fwd_components.h"
#include "game/ballance/state.h"
#include "game/ballance/breakable/breakable_component.h"
#include "game/ballance/grapple/grapple_component.h"
#include "physics/physics_world.h"
#include "game/ballance/ballance_layers.h"

namespace Ballance
{
static glm::mat4 NodeModelSpace(const Core::HeapArray<Assets::Node>& nodes, uint32_t nodeIndex)
{
    glm::mat4 m(1.0f);
    for (uint32_t n = nodeIndex; n != ~0u; n = nodes[n].parent) {
        const Assets::Node& node = nodes[n];
        m = glm::translate(glm::mat4(1.0f), node.localTranslation) * glm::mat4_cast(node.localRotation) * glm::scale(glm::mat4(1.0f), node.localScale) * m;
    }
    return m;
}

/** v turned toward perpendicular just enough that its direction is at most maxCos along axis (unit); its length is kept. */
static glm::vec3 LimitAlignment(const glm::vec3& v, const glm::vec3& axis, float maxCos)
{
    const float length = glm::length(v);
    if (length < 1e-6f) { return v; }
    const float c = glm::dot(v, axis) / length;
    if (std::abs(c) <= maxCos) { return v; }
    const glm::vec3 perp = v - c * length * axis;
    const float perpLength = glm::length(perp);
    const glm::vec3 side = perpLength > 1e-6f ? perp / perpLength : glm::normalize(glm::cross(axis, std::abs(axis.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f)));
    return length * (std::copysign(maxCos, c) * axis + std::sqrt(1.0f - maxCos * maxCos) * side);
}

static void ReleaseBreakableRuntime(Engine::IAssetLoader* assetLoader, Component::BreakableRuntime& runtime)
{
    if (runtime.model.IsValid()) { assetLoader->UnloadModel(runtime.model); }
    for (const Assets::PhysicsColliderHandle handle : runtime.colliders) {
        if (handle.IsValid()) { assetLoader->UnloadCollider(handle); }
    }
    runtime.model = {};
    runtime.colliders.Clear();
}

static void DropBreakableRuntime(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    registry.Remove<Component::BreakableRuntime>(entity);
}

static void BreakNearCamera(Engine::EngineContext* ctx, Engine::EngineState* state, Core::Span<const char*>)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "Console/b.crate.break"};
    constexpr float RADIUS = 10.0f;
    if (!Engine::IsRunning(state)) {
        Engine::Console::Print(state, "  b.crate.break: needs play or simulate");
        return;
    }
    const auto* camera = registry.TryGet<Component::CameraRuntime>(state->renderedCamera);
    if (!camera) {
        Engine::Console::Print(state, "  b.crate.break: no rendered camera");
        return;
    }
    const glm::vec3 origin = camera->currentViewData.cameraPos;

    auto view = registry.View<Component::BreakableComponent>();
    auto nearby = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), std::max(view.size(), size_t{1}));
    for (const entt::entity entity : view) {
        if (glm::distance(registry.Get<Component::WorldTransformRuntime>(entity).translation, origin) <= RADIUS) {
            nearby.PushBack(entity);
        }
    }
    uint32_t broken = 0;
    for (const entt::entity entity : nearby) {
        if (Break(ctx, entity, registry)) { ++broken; }
    }
    Engine::Console::Print(state, Core::InlineString<256>::Format("  broke %u of %zu breakables within %.0f m", broken, nearby.Size(), RADIUS).c_str());
}

void RegisterBreakableCommands(Engine::EngineState* state)
{
    Engine::Console::Register(state, Engine::Origin::Game, "b.crate.break", "Breaks every breakable within 10 m of the camera (play or simulate)", &BreakNearCamera);
}

void ConnectBreakableObservers(Engine::Registry& registry)
{
    registry.ConnectDestroy<Component::BreakableRuntime, &Component::BreakableRuntime::OnDestroy>();
    registry.ConnectUpdate<Component::BreakableComponent, &DropBreakableRuntime>();
    registry.ConnectDestroy<Component::BreakableComponent, &DropBreakableRuntime>();
}

void DisconnectBreakableObservers(Engine::Registry& registry)
{
    registry.DisconnectDestroy<Component::BreakableRuntime, &Component::BreakableRuntime::OnDestroy>();
    registry.DisconnectUpdate<Component::BreakableComponent, &DropBreakableRuntime>();
    registry.DisconnectDestroy<Component::BreakableComponent, &DropBreakableRuntime>();
}

void AcquireBreakableAssets(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::BreakableComponent>(entt::exclude<Component::BreakableRuntime>);
    if (view.size_hint() == 0) { return; }

    Engine::IAssetLoader* assetLoader = &registry.Assets();
    auto acquired = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), view.size_hint());
    for (const auto& [entity, breakable] : view.each()) {
        const auto* meta = assetLoader->GetModelMetadata(breakable.brokenModelId);
        if (!meta || assetLoader->IsModelFrozen(breakable.brokenModelId)) { continue; }
        acquired.PushBack(entity);
    }
    for (const entt::entity entity : acquired) {
        const Assets::ModelID brokenModelId = registry.Get<Component::BreakableComponent>(entity).brokenModelId;
        const auto* meta = assetLoader->GetModelMetadata(brokenModelId);
        Component::BreakableRuntime runtime{.model = assetLoader->LoadModel(brokenModelId)};
        for (uint32_t n = 0; n < meta->nodes.Size() && !runtime.colliders.IsFull(); ++n) {
            if (meta->nodes[n].meshIndex == ~0u) { continue; }
            runtime.colliders.PushBack(assetLoader->LoadModelCollider(brokenModelId, Assets::PhysicsColliderKind::ConvexHull, n));
        }
        registry.Set<Component::BreakableRuntime>(entity, runtime);
    }
}

void UpdateSelfDestruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::SelfDestructComponent, Component::BreakableComponent>();
    if (view.size_hint() == 0) { return; }

    const float dt = state->timeFrame->deltaTime;
    auto due = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), view.size_hint());
    for (const auto& [entity, selfDestruct, breakable] : view.each()) {
        Component::SelfDestructRuntime* existing = registry.TryGetMut<Component::SelfDestructRuntime>(entity);
        Component::SelfDestructRuntime added{};
        Component::SelfDestructRuntime& run = existing ? *existing : added;
        run.elapsed += dt;
        if (run.elapsed >= selfDestruct.delay) { due.PushBack(entity); }
        if (!existing) { registry.Set<Component::SelfDestructRuntime>(entity, added); }
    }
    for (const entt::entity entity : due) {
        if (Break(ctx, entity, registry)) {
            registry.Remove<Component::SelfDestructComponent,Component::SelfDestructRuntime>(entity);
        }
    }
}

static constexpr int32_t DEBRIS_VARIANTS = 6;

static void SpawnDebris(Engine::EngineState* state, Engine::SystemRegistry& registry, const Component::DebrisBurstComponent& burst, const Transform& world)
{
    const int32_t variant = Random::Range(0, DEBRIS_VARIANTS);
    const float size = glm::mix(burst.sizeMin, burst.sizeMax, static_cast<float>(variant) / static_cast<float>(DEBRIS_VARIANTS - 1));
    Assets::BoxParams box{};
    box.sizeX = size;
    box.sizeY = size * 0.6f;
    box.sizeZ = size * 0.8f;
    box.fractureTop = size * 0.2f;
    box.fractureBottom = size * 0.2f;
    box.fractureSeed = 7000u + static_cast<uint32_t>(variant);
    const glm::vec3 half{box.sizeX * 0.5f, box.sizeY * 0.5f, box.sizeZ * 0.5f};

    const entt::entity piece = Engine::CreateSceneEntity(state, registry);
    registry.Add<Component::DoNotSerializeTag>(piece);
    registry.GetMut<Component::NameComponent>(piece).name = Core::InlineString<128>("Debris");

    const glm::vec3 local{Random::Range(-1.0f, 1.0f) * burst.extent.x, Random::Range(-1.0f, 1.0f) * burst.extent.y, Random::Range(-1.0f, 1.0f) * burst.extent.z};
    auto& transform = registry.GetMut<Component::TransformComponent>(piece);
    transform.translation = world.translation + world.rotation * (local * world.scale);
    transform.rotation = glm::angleAxis(Random::Range(0.0f, glm::two_pi<float>()), Random::UnitVector());
    transform.mobility = Component::Mobility::Movable;

    registry.Add<Component::ProceduralMeshComponent>(piece, Component::ProceduralMeshComponent{.params = box, .material = burst.material, .renderOffset = -half});

    Component::PhysicsBodyDesc desc{
        .motionType = Component::PhysicsMotionType::Dynamic,
        .mass = std::max(0.2f, box.sizeX * box.sizeY * box.sizeZ * 2400.0f),
        .friction = 0.6f,
        .restitution = 0.1f,
        .layerOverride = Layers::DEBRIS,
    };
    desc.shapes.PushBack(Component::PhysicsShapeDesc{.geometry = Component::BoxShape{.halfExtents = half}});
    registry.Add<Component::PhysicsBodyDesc>(piece, desc);
    registry.Add<Component::SetVelocityRequest>(piece, Component::SetVelocityRequest{
        .linearVelocity = world.rotation * burst.velocity + Random::InsideUnitSphere() * burst.spread,
        .angularVelocity = Random::UnitVector() * Random::Range(2.0f, 8.0f),
    });
    registry.Add<Component::DebrisRuntime>(piece, Component::DebrisRuntime{.lifetime = burst.lifetime * Random::Range(0.8f, 1.2f)});
}

void UpdateDebrisBursts(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    const float dt = state->timeFrame->deltaTime;
    for (const auto& [entity, debris] : registry.View<Engine::Mut<Component::DebrisRuntime>>().each()) {
        debris.age += dt;
        if (debris.age >= debris.lifetime && debris.lifetime >= 0.0f) {
            debris.lifetime = -1.0f;
            registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = entity});
        }
    }

    auto bursts = registry.View<Component::DebrisBurstComponent, Component::DebrisBurstRuntime>();
    if (bursts.size_hint() == 0) { return; }
    struct Due
    {
        entt::entity entity;
        int32_t count;
    };
    auto due = Core::ArenaFixedVector<Due>(&ctx->gameplayArena.Get(), bursts.size_hint());
    for (const auto& [entity, burst, run] : bursts.each()) {
        const float progress = burst.duration > 0.0f ? (run.elapsed + dt) / burst.duration : 1.0f;
        const int32_t target = std::min(burst.count, static_cast<int32_t>(std::ceil(static_cast<float>(burst.count) * progress)));
        due.PushBack(Due{entity, std::max(0, target - run.spawned)});
    }
    for (const Due& d : due) {
        const Component::DebrisBurstComponent burst = registry.Get<Component::DebrisBurstComponent>(d.entity);
        Component::DebrisBurstRuntime run = registry.Get<Component::DebrisBurstRuntime>(d.entity);
        const Transform world = Component::ComputeWorldTransform(registry, d.entity);
        for (int32_t i = 0; i < d.count; i++) { SpawnDebris(state, registry, burst, world); }
        run.elapsed += dt;
        run.spawned += d.count;
        if (run.spawned >= burst.count) { registry.Remove<Component::DebrisBurstRuntime>(d.entity); }
        else { registry.Set<Component::DebrisBurstRuntime>(d.entity, run); }
    }
}

void ShatterOnContact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto shatterers = registry.View<Component::ShatterOnContactTag>();
    if (shatterers.size() == 0) { return; }

    const Engine::ContactIndex& contacts = registry.Service<Engine::ContactIndex>();
    size_t touching = 0;
    for (const entt::entity shatterer : shatterers) { touching += contacts.ContactsOf(shatterer).Size(); }
    if (touching == 0) { return; }
    auto struck = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), touching);
    for (const entt::entity shatterer : shatterers) {
        for (const Engine::Contact& contact : contacts.ContactsOf(shatterer)) {
            if (contact.bNew && contact.other != entt::null) { struck.PushBack(contact.other); }
        }
    }
    for (const entt::entity other : struck) { Break(ctx, other, registry); }
}

void UpdateImpactTriggers(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    for (const entt::entity entity : registry.View<Component::ImpactRequest>()) { registry.Remove<Component::ImpactRequest>(entity); }
    auto view = registry.View<Component::ImpactTriggerComponent>();
    if (view.size() == 0) { return; }

    const float dt = state->timeFrame->deltaTime;
    for (const auto& [entity, trigger] : view.each()) {
        const auto* run = registry.TryGet<Component::ImpactTriggerRuntime>(entity);
        if (run && run->bFired) { continue; }
        const entt::entity hold = trigger.hold.Get(state, registry);
        if (hold != entt::null && !trigger.bWhileHeld) {
            const auto* constraint = registry.TryGet<Component::ConstraintRuntime>(hold);
            if (!constraint || !constraint->bReleased) { continue; }
        }
        Component::ImpactTriggerRuntime next = run ? *run : Component::ImpactTriggerRuntime{};
        next.looseTime += dt;
        registry.Set<Component::ImpactTriggerRuntime>(entity, next);
    }

    const Physics::PhysicsWorld& physicsWorld = registry.Service<Physics::PhysicsWorld>();
    auto isStatic = [&](entt::entity entity) {
        const auto* body = entity != entt::null ? Component::FindBody(registry, entity) : nullptr;
        return !body || physicsWorld.GetBodyState(body->bodyID).motionType == Physics::MotionType::Static;
    };
    struct Hit
    {
        entt::entity entity;
        Component::ImpactRequest impact;
    };
    const Engine::ContactIndex& contacts = registry.Service<Engine::ContactIndex>();
    auto hits = Core::ArenaFixedVector<Hit>(&ctx->gameplayArena.Get(), view.size());
    for (const auto& [entity, trigger] : view.each()) {
        const auto* run = registry.TryGet<Component::ImpactTriggerRuntime>(entity);
        if (run && run->bFired) { continue; }
        if (run && run->bFireRequested) {
            hits.PushBack(Hit{entity, Component::ImpactRequest{.point = run->firePoint}});
            continue;
        }
        if (!run || run->looseTime < trigger.grace) { continue; }
        for (const Engine::Contact& contact : contacts.ContactsOf(entity)) {
            if (!contact.bNew || contact.bSensor || contact.closingSpeed < trigger.minSpeed) { continue; }
            if (trigger.bStaticOnly && !isStatic(contact.other)) { continue; }
            hits.PushBack(Hit{entity, Component::ImpactRequest{.point = contact.point, .normal = contact.normal, .speed = contact.closingSpeed}});
            break;
        }
    }
    for (const Hit& hit : hits) {
        const Component::ImpactTriggerComponent& trigger = registry.Get<Component::ImpactTriggerComponent>(hit.entity);
        const entt::entity hold = trigger.bReleasesHold ? trigger.hold.Get(state, registry) : entt::null;
        if (hold != entt::null) { registry.Set<Component::ConstraintReleaseRequest>(hold); }
        const auto* run = registry.TryGet<Component::ImpactTriggerRuntime>(hit.entity);
        registry.Set<Component::ImpactTriggerRuntime>(hit.entity, Component::ImpactTriggerRuntime{.looseTime = run ? run->looseTime : 0.0f, .bFired = true});
        registry.Set<Component::ImpactRequest>(hit.entity, hit.impact);
    }
}

static constexpr float LIGHT_OUT_SPEED = 2.0f;

void LightsOutOnLanding(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    const Physics::PhysicsWorld& physicsWorld = registry.Service<Physics::PhysicsWorld>();
    const Engine::ContactIndex& contacts = registry.Service<Engine::ContactIndex>();
    auto landed = [&](entt::entity light) {
        for (entt::entity at = light; at != entt::null;) {
            if (const auto* body = registry.TryGet<Component::PhysicsBodyRuntime>(at)) {
                if (physicsWorld.GetBodyState(body->bodyID).motionType != Physics::MotionType::Dynamic) { return false; }
                for (const Engine::Contact& contact : contacts.ContactsOf(at)) {
                    if (contact.bNew && !contact.bSensor && contact.closingSpeed >= LIGHT_OUT_SPEED) { return true; }
                }
                return false;
            }
            const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(at);
            at = hierarchy ? hierarchy->parent : entt::null;
        }
        return false;
    };
    auto out = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), registry.View<Component::AreaLightRuntime>().size() + registry.View<Component::SphereLightRuntime>().size() + 1);
    for (const auto& [entity, light] : registry.View<Component::AreaLightRuntime>().each()) {
        if (light.bSwitchedOn && landed(entity)) { out.PushBack(entity); }
    }
    for (const auto& [entity, light] : registry.View<Component::SphereLightRuntime>().each()) {
        if (light.bSwitchedOn && landed(entity)) { out.PushBack(entity); }
    }
    for (const entt::entity entity : out) { Component::SwitchLight(registry, entity, false); }
}

void BreakOnImpact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::BreakOnImpactComponent, Component::ImpactRequest>();
    if (view.size_hint() == 0) { return; }
    auto struck = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), view.size_hint());
    for (const auto& [entity, onImpact, impact] : view.each()) {
        const entt::entity glue = onImpact.glue.Get(state, registry);
        if (glue != entt::null) {
            for (const auto& [constraint, joint, hierarchy] : registry.View<Component::ConstraintComponent, Component::HierarchyComponent>().each()) {
                if (hierarchy.parent == glue) { registry.Set<Component::ConstraintReleaseRequest>(constraint); }
            }
        }
        struck.PushBack(entity);
    }
    for (const entt::entity entity : struck) { Break(ctx, entity, registry); }
}

void DentOnImpact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::DentOnImpactComponent, Component::SplineMeshComponent, Component::ImpactRequest>(entt::exclude<Component::SplineDentRuntime>);
    if (view.size_hint() == 0) { return; }
    auto struck = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), view.size_hint());
    for (const auto& [entity, dent, mesh, impact] : view.each()) { struck.PushBack(entity); }
    for (const entt::entity entity : struck) {
        const Component::ImpactRequest& impact = registry.Get<Component::ImpactRequest>(entity);
        const Component::WorldTransformRuntime& world = registry.Get<Component::WorldTransformRuntime>(entity);
        const Component::DentOnImpactComponent& dent = registry.Get<Component::DentOnImpactComponent>(entity);
        const Vec3 offset = registry.Get<Component::SplineMeshComponent>(entity).renderOffset;
        const Quat inverse = glm::inverse(world.rotation);
        registry.Set<Component::SplineDentRuntime>(entity, Component::SplineDentRuntime{
            .center = inverse * (impact.point - world.translation) / world.scale - offset,
            .push = inverse * -impact.normal * dent.depth,
            .radius = dent.radius,
        });
        registry.Remove<Component::SplineMeshLoadingFlag>(entity);
        registry.Set<Component::SplineMeshLoadRequest>(entity);
    }
}

struct ShatterPayload
{
    entt::entity entity;
    Vec3 impactPoint;
};

static void ApplyShatter(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const ShatterPayload& payload)
{
    ZoneScoped;
    const entt::entity entity = payload.entity;
    if (!registry.Valid(entity)) { return; }
    const auto* sourceMesh = registry.TryGet<Component::SplineMeshComponent>(entity);
    const auto* sourceShatter = registry.TryGet<Component::ShatterOnImpactComponent>(entity);
    if (!sourceMesh || !sourceShatter) { return; }
    const Component::SplineMeshComponent mesh = *sourceMesh;
    const Component::ShatterOnImpactComponent shatter = *sourceShatter;
    Assets::SplineParams params = Component::ToSplineParams(mesh);
    params.shardCount = glm::min(shatter.count, Assets::MAX_SPLINE_SHARDS);
    params.shardSeed = shatter.seed;
    if (!Assets::CanShardSpline(params)) { return; }

    const int ringCount = Core::SplineRingCount(params.spline, params.segmentsPerSpan);
    if (ringCount < 2) { return; }
    auto frames = Core::ArenaFixedVector<Core::SplineFrame>(&ctx->gameplayArena.Get(), static_cast<size_t>(ringCount));
    for (int i = 0; i < ringCount; i++) { frames.PushBack(Core::SplineFrame{}); }
    if (!Core::SampleSplineFrames(params.spline, params.segmentsPerSpan, params.rollAngle, Core::Span<Core::SplineFrame>(frames.Data(), frames.Size()))) { return; }
    auto along = Core::ArenaFixedVector<float>(&ctx->gameplayArena.Get(), static_cast<size_t>(ringCount));
    float travelled = 0.0f;
    for (int i = 0; i < ringCount; i++) {
        if (i > 0) { travelled += glm::distance(frames[i].pos, frames[i - 1].pos); }
        along.PushBack(travelled);
    }
    const Core::Span<const Core::SplineFrame> frameSpan(frames.Data(), frames.Size());
    const Core::Span<const float> alongSpan(along.Data(), along.Size());

    Assets::SplineShardStrip strips[Assets::MAX_SPLINE_SHARD_STRIPS];
    const int32_t stripCount = Assets::BuildSplineShardStrips(params, travelled, strips);
    if (stripCount == 0) { return; }

    const int32_t n = params.sides;
    const float wall = params.TubeWall();
    const float halfAngle = glm::pi<float>() / static_cast<float>(n);
    const float faceHalfWidth = (params.radius + wall) * glm::sin(halfAngle);
    const float plateDepth = (params.radius + wall * 0.5f) * glm::cos(halfAngle);
    const float plateHalfThickness = wall * glm::cos(halfAngle) * 0.5f;

    struct Plate
    {
        Vec3 center;
        Vec3 halfExtents;
        Quat rotation;
    };
    auto makePlate = [&](int32_t column, float v0, float v1) {
        const Core::SplineFrame frame = Assets::SplineFrameAtDistance(frameSpan, alongSpan, (v0 + v1) * 0.5f);
        const float theta = 2.0f * halfAngle * (static_cast<float>(column) + 0.5f);
        const Vec3 out = glm::cos(theta) * frame.rRight + glm::sin(theta) * frame.rUp;
        const Vec3 across = -glm::sin(theta) * frame.rRight + glm::cos(theta) * frame.rUp;
        return Plate{
            .center = mesh.renderOffset + frame.pos + out * plateDepth,
            .halfExtents = {faceHalfWidth, glm::max(v1 - v0, 0.02f) * 0.5f, plateHalfThickness},
            .rotation = glm::quat_cast(glm::mat3(across, frame.tangent, out)),
        };
    };
    // the jagged band at either end is shared with the neighbour, so a box covers only the solid span between
    auto solidSpan = [](const Assets::SplineShardStrip& first, const Assets::SplineShardStrip& last, float& v0, float& v1) {
        v0 = glm::max(first.start[0], glm::max(first.start[1], first.start[2]));
        v1 = glm::min(last.end[0], glm::min(last.end[1], last.end[2]));
        if (v1 - v0 < 0.05f) {
            v0 = first.start[1];
            v1 = last.end[1];
        }
    };
    auto volumeOf = [](const Plate& plate) { return plate.halfExtents.x * plate.halfExtents.y * plate.halfExtents.z; };

    Plate plates[Assets::MAX_SPLINE_SHARD_STRIPS];
    Vec3 cellCenter[Assets::MAX_SPLINE_SHARDS]{};
    float cellVolume[Assets::MAX_SPLINE_SHARDS]{};
    uint32_t present = 0u;
    float totalVolume = 0.0f;
    for (int32_t i = 0; i < stripCount; i++) {
        float v0, v1;
        solidSpan(strips[i], strips[i], v0, v1);
        plates[i] = makePlate(strips[i].column, v0, v1);
        const float volume = volumeOf(plates[i]);
        cellCenter[strips[i].shard] += plates[i].center * volume;
        cellVolume[strips[i].shard] += volume;
        present |= 1u << strips[i].shard;
        totalVolume += volume;
    }

    // what stays whole gets one box per unbroken run of a face, so a cell is only knocked loose while the rest still fits a body
    auto remainderBoxes = [&](uint32_t loose) {
        int32_t boxes = 0;
        for (int32_t i = 0; i < stripCount; i++) {
            if (loose >> strips[i].shard & 1u) { continue; }
            if (i == 0 || strips[i - 1].column != strips[i].column || (loose >> strips[i - 1].shard & 1u)) { boxes++; }
        }
        return boxes;
    };

    const Transform world = Component::ComputeWorldTransform(registry, entity);
    uint32_t loose = present;
    if (shatter.loose > 0) {
        const Vec3 local = glm::inverse(world.rotation) * (payload.impactPoint - world.translation) / world.scale;
        int32_t order[Assets::MAX_SPLINE_SHARDS];
        int32_t cells = 0;
        for (int32_t k = 0; k < params.shardCount; k++) {
            if (present >> k & 1u) { order[cells++] = k; }
        }
        auto distanceTo = [&](int32_t k) { return glm::distance(cellCenter[k] / cellVolume[k], local); };
        std::sort(order, order + cells, [&](int32_t a, int32_t b) { return distanceTo(a) < distanceTo(b); });
        loose = 0u;
        int32_t taken = 0;
        for (int32_t c = 0; c < cells && taken < shatter.loose && taken < cells - 1; c++) {
            const uint32_t trial = loose | 1u << order[c];
            if (remainderBoxes(trial) > Component::MAX_BODY_SHAPES) { continue; }
            loose = trial;
            taken++;
        }
        if (loose == 0u) { return; }
    }

    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    glm::vec3 centerOfMass = world.translation;
    if (const auto* body = Component::FindBody(registry, entity)) {
        const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
        linearVelocity = physics.GetLinearVelocity(body->bodyID);
        angularVelocity = physics.GetAngularVelocity(body->bodyID);
        centerOfMass = physics.GetCenterOfMassPosition(body->bodyID);
    }
    const auto* sourceDesc = registry.TryGet<Component::PhysicsBodyDesc>(entity);
    const Component::PhysicsBodyDesc desc = sourceDesc ? *sourceDesc : Component::PhysicsBodyDesc{.layerOverride = Layers::DEBRIS};
    const auto* sourceFlags = registry.TryGet<Component::RenderFlagsComponent>(entity);
    const Component::RenderFlagsComponent flags = sourceFlags ? *sourceFlags : Component::RenderFlagsComponent{};
    const auto* sourceName = registry.TryGet<Component::NameComponent>(entity);
    const Core::InlineString<128> name = sourceName ? sourceName->name : Core::InlineString<128>("Shattered");

    auto spawnPiece = [&](uint32_t mask, Core::Span<const Plate> pieceplates, bool bScatter, const Core::InlineString<128>& pieceName) {
        Component::PhysicsBodyDesc pieceDesc{
            .motionType = Component::PhysicsMotionType::Dynamic,
            .friction = desc.friction,
            .restitution = desc.restitution,
            .motionQuality = Component::PhysicsMotionQuality::LinearCast,
            .layerOverride = desc.layerOverride,
        };
        float volume = 0.0f;
        Vec3 centroid{0.0f};
        for (const Plate& plate : pieceplates) {
            pieceDesc.shapes.PushBack(Component::PhysicsShapeDesc{.geometry = Component::BoxShape{plate.halfExtents}, .offset = plate.center, .rotation = plate.rotation});
            volume += volumeOf(plate);
            centroid += plate.center * volumeOf(plate);
        }
        centroid /= volume;
        pieceDesc.mass = desc.mass * volume / totalVolume;

        Component::SplineMeshComponent pieceMesh = mesh;
        pieceMesh.shardCount = params.shardCount;
        pieceMesh.shardSeed = params.shardSeed;
        pieceMesh.shardMask = mask;

        const entt::entity piece = Engine::CreateSceneEntity(state, registry);
        registry.Add<Component::DoNotSerializeTag>(piece);
        registry.Add<Component::ShardTag>(piece);
        registry.GetMut<Component::NameComponent>(piece).name = pieceName;
        auto& transform = registry.GetMut<Component::TransformComponent>(piece);
        transform.translation = world.translation;
        transform.rotation = world.rotation;
        transform.scale = world.scale;
        transform.mobility = Component::Mobility::Movable;
        registry.Add<Component::SplineMeshComponent>(piece, pieceMesh);
        registry.Set<Component::RenderFlagsComponent>(piece, flags);
        registry.Add<Component::PhysicsBodyDesc>(piece, pieceDesc);

        const Vec3 offset = world.translation + world.rotation * (centroid * world.scale) - centerOfMass;
        const float offsetLength = glm::length(offset);
        const float scatter = bScatter && offsetLength > 1e-4f ? shatter.scatterSpeed / offsetLength : 0.0f;
        registry.Add<Component::SetVelocityRequest>(piece, Component::SetVelocityRequest{
            .linearVelocity = linearVelocity + glm::cross(angularVelocity, offset) + scatter * offset,
            .angularVelocity = angularVelocity + (bScatter ? Random::UnitVector() * (shatter.scatterSpin * Random::Range(0.5f, 1.0f)) : Vec3(0.0f)),
        });
        return piece;
    };

    auto pieces = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), static_cast<size_t>(params.shardCount + 1));
    Plate pieceplates[Assets::MAX_SPLINE_SHARD_STRIPS];
    for (int32_t k = 0; k < params.shardCount; k++) {
        if ((loose >> k & 1u) == 0u) { continue; }
        int32_t count = 0;
        for (int32_t i = 0; i < stripCount; i++) {
            if (strips[i].shard == k) { pieceplates[count++] = plates[i]; }
        }
        pieces.PushBack(spawnPiece(1u << k, Core::Span<const Plate>(pieceplates, static_cast<size_t>(count)), true, Core::InlineString<128>::Format("%s Shard %d", name.c_str(), k + 1)));
    }
    if (loose != present) {
        int32_t count = 0;
        for (int32_t i = 0; i < stripCount; i++) {
            if (loose >> strips[i].shard & 1u) { continue; }
            int32_t last = i;
            while (last + 1 < stripCount && strips[last + 1].column == strips[i].column && (loose >> strips[last + 1].shard & 1u) == 0u) { last++; }
            float v0, v1;
            solidSpan(strips[i], strips[last], v0, v1);
            pieceplates[count++] = makePlate(strips[i].column, v0, v1);
            i = last;
        }
        pieces.PushBack(spawnPiece(present & ~loose, Core::Span<const Plate>(pieceplates, static_cast<size_t>(count)), false, Core::InlineString<128>::Format("%s Remainder", name.c_str())));
        // every piece sits at the source's origin, so the nearest-piece tie goes to the first: the remainder keeps the constraints
        std::swap(pieces[0], pieces[pieces.Size() - 1]);
    }

    Engine::MoveConstraintsToPieces(registry, entity, pieces);
    registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = entity});
}

void ShatterOnImpact(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::ShatterOnImpactComponent, Component::ImpactRequest>();
    if (view.size_hint() == 0) { return; }
    auto struck = Core::ArenaFixedVector<ShatterPayload>(&ctx->gameplayArena.Get(), view.size_hint());
    for (const auto& [entity, shatter, impact] : view.each()) { struck.PushBack(ShatterPayload{.entity = entity, .impactPoint = impact.point}); }
    for (const ShatterPayload& hit : struck) { registry.RunExclusive<&ApplyShatter>(hit); }
}

void BallImpactBreaks(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    const PhysicsCharacter* character = ctx->GetGameState<State>()->playerController.GetCharacter();
    const entt::entity ball = character ? character->GetEntity() : entt::null;
    if (ball == entt::null) { return; }

    const Physics::PhysicsWorld& physicsWorld = registry.Service<Physics::PhysicsWorld>();
    const auto* ballBody = Component::FindBody(registry, ball);
    for (const Engine::Contact& contact : registry.Service<Engine::ContactIndex>().ContactsOf(ball)) {
        if (!contact.bNew || contact.other == entt::null) { continue; }
        const auto* breakable = registry.TryGet<Component::BreakableComponent>(contact.other);
        if (!breakable || breakable->impactBreakSpeed <= 0.0f || contact.closingSpeed < breakable->impactBreakSpeed) { continue; }
        if (breakable->bGrappleOnly && !registry.Has<Component::GrappleLaunchRuntime>(ball)) { continue; }

        const auto* otherBody = Component::FindBody(registry, contact.other);
        const Vec3 relative = (ballBody ? physicsWorld.GetLinearVelocity(ballBody->bodyID) : Vec3(0.0f)) - (otherBody ? physicsWorld.GetLinearVelocity(otherBody->bodyID) : Vec3(0.0f));
        Break(ctx, contact.other, registry, relative - contact.normal * glm::dot(relative, contact.normal) + contact.normal * contact.closingSpeed, &contact.point);
    }
}

static const Assets::StaticModel* FindBrokenModel(Engine::EngineContext* ctx, entt::entity entity, const Engine::SystemRegistry& registry)
{
    const auto* runtime = registry.Has<Component::BreakableComponent>(entity) ? registry.TryGet<Component::BreakableRuntime>(entity) : nullptr;
    if (!runtime) { return nullptr; }
    const Assets::StaticModel* brokenModel = registry.Assets().GetModel(runtime->model);
    return brokenModel && brokenModel->modelLoadState == Assets::StaticModel::ModelLoadState::Loaded ? brokenModel : nullptr;
}

struct BreakPayload
{
    entt::entity entity;
    Vec3 impactVelocity;
    Vec3 impactPoint;
    bool bHasImpactPoint;
};

static bool IsStump(const char* nodeName)
{
    return std::strncmp(nodeName, "Stump", 5) == 0;
}

static void ApplyBreak(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const BreakPayload& payload)
{
    ZoneScoped;
    const entt::entity entity = payload.entity;
    if (!registry.Valid(entity)) { return; }
    const Assets::StaticModel* brokenModel = FindBrokenModel(ctx, entity, registry);
    if (!brokenModel) { return; }
    const auto* breakable = registry.TryGet<Component::BreakableComponent>(entity);

    const Core::HeapArray<Assets::Node>& nodes = brokenModel->modelData.nodes;
    const Core::HeapArray<Assets::MeshInformation>& meshes = brokenModel->modelData.meshes;
    uint32_t shardCount = 0;
    for (const Assets::Node& node : nodes) {
        if (node.meshIndex < meshes.Size()) { ++shardCount; }
    }
    if (shardCount == 0) { return; }

    const Assets::ModelID brokenModelId = breakable->brokenModelId;
    const float scatterSpeed = breakable->scatterSpeed;
    const float scatterSpin = breakable->scatterSpin;
    const Vec3 carry = payload.impactVelocity * breakable->impactCarry;

    const Transform world = Component::ComputeWorldTransform(registry, entity);
    const glm::mat4 worldMatrix = world.GetMatrix();

    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    glm::vec3 centerOfMass = world.translation;
    if (const auto* body = Component::FindBody(registry, entity)) {
        linearVelocity = registry.Service<Physics::PhysicsWorld>().GetLinearVelocity(body->bodyID);
        angularVelocity = registry.Service<Physics::PhysicsWorld>().GetAngularVelocity(body->bodyID);
        centerOfMass = registry.Service<Physics::PhysicsWorld>().GetCenterOfMassPosition(body->bodyID);
    }

    const auto* desc = registry.TryGet<Component::PhysicsBodyDesc>(entity);
    const float shardMass = (desc ? desc->mass : 1.0f) / static_cast<float>(shardCount);
    const float friction = desc ? desc->friction : 0.5f;
    const float restitution = desc ? desc->restitution : 0.0f;

    constexpr float MAX_THIN_AXIS_SPIN_ALIGNMENT = 0.5f;

    const auto* name = registry.TryGet<Component::NameComponent>(entity);
    const auto* overrides = registry.TryGet<Component::StaticMeshOverridesComponent>(entity);
    auto shards = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), shardCount);
    for (uint32_t n = 0; n < nodes.Size(); ++n) {
        const uint32_t meshIndex = nodes[n].meshIndex;
        if (meshIndex >= meshes.Size()) { continue; }

        const glm::mat4 m = worldMatrix * NodeModelSpace(nodes, n);
        const glm::vec3 position{m[3]};
        const glm::vec3 scale{glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))};
        const glm::quat rotation = glm::quat_cast(glm::mat3(glm::vec3(m[0]) / scale.x, glm::vec3(m[1]) / scale.y, glm::vec3(m[2]) / scale.z));

        const bool bStump = IsStump(nodes[n].name.c_str());
        const entt::entity shard = Engine::CreateSceneEntity(state, registry);
        registry.Add<Component::DoNotSerializeTag>(shard);
        registry.GetMut<Component::NameComponent>(shard).name = Core::InlineString<128>::Format("%s %s", name ? name->name.c_str() : "Broken", nodes[n].name.c_str());

        auto& transform = registry.GetMut<Component::TransformComponent>(shard);
        transform.translation = position;
        transform.rotation = rotation;
        transform.scale = scale;
        transform.mobility = Component::Mobility::Movable;

        registry.Add<Component::StaticMeshComponent>(shard, Component::StaticMeshComponent{.modelId = brokenModelId, .nodeIndex = n});
        if (overrides) { registry.Add<Component::StaticMeshOverridesComponent>(shard, Component::StaticMeshOverridesComponent{.materialOverrides = overrides->materialOverrides}); }

        Component::PhysicsShapeDesc shape{.geometry = Component::ColliderShape{.meshSourceModelId = brokenModelId, .meshSourceNodeIndex = n}, .bakedScale = scale};
        if (bStump) {
            Component::PhysicsBodyDesc stumpDesc{.motionType = Component::PhysicsMotionType::Static, .friction = friction, .restitution = restitution};
            stumpDesc.shapes.PushBack(shape);
            registry.Add<Component::PhysicsBodyDesc>(shard, stumpDesc);
            continue;
        }
        shards.PushBack(shard);
        registry.Add<Component::ShardTag>(shard);

        Component::PhysicsBodyDesc shardDesc{
            .motionType = Component::PhysicsMotionType::Dynamic,
            .mass = shardMass,
            .density = breakable->shardDensity,
            .friction = friction,
            .restitution = restitution,
            .motionQuality = Component::PhysicsMotionQuality::LinearCast,
            .layerOverride = Layers::DEBRIS,
            .bEnhancedInternalEdgeRemoval = true,
        };
        shardDesc.shapes.PushBack(shape);
        registry.Add<Component::PhysicsBodyDesc>(shard, shardDesc);

        glm::vec3 boundsMin(1e30f);
        glm::vec3 boundsMax(-1e30f);
        for (const Assets::PrimitiveProperty& primitive : meshes[meshIndex].primitiveProperties) {
            boundsMin = glm::min(boundsMin, primitive.boundingBoxMin);
            boundsMax = glm::max(boundsMax, primitive.boundingBoxMax);
        }
        const glm::vec3 extent = (boundsMax - boundsMin) * scale;
        const int thin = extent.x <= extent.y && extent.x <= extent.z ? 0 : (extent.y <= extent.z ? 1 : 2);
        glm::vec3 thinAxis(0.0f);
        thinAxis[thin] = 1.0f;
        const glm::vec3 spin = LimitAlignment(Random::UnitVector() * (scatterSpin * Random::Range(0.5f, 1.0f)), rotation * thinAxis, MAX_THIN_AXIS_SPIN_ALIGNMENT);

        const glm::vec3 centre{m * glm::vec4((boundsMin + boundsMax) * 0.5f, 1.0f)};
        const glm::vec3 offset = centre - centerOfMass;
        const glm::vec3 outward = offset - glm::vec3(0.0f, glm::min(offset.y, 0.0f), 0.0f);
        const float outwardLength = glm::length(outward);
        const glm::vec3 shardCarry = offset.y < 0.0f ? glm::vec3(carry.x, glm::max(carry.y, 0.0f), carry.z) : carry;
        float carryScale = 1.0f;
        if (payload.bHasImpactPoint && breakable->impactRadius > 0.0f) {
            const float d = glm::length(centre - payload.impactPoint) / breakable->impactRadius;
            carryScale = 1.0f / (1.0f + d * d);
        }
        registry.Add<Component::SetVelocityRequest>(shard,Component::SetVelocityRequest{
            .linearVelocity = linearVelocity + glm::cross(angularVelocity, offset) + (outwardLength > 1e-4f ? scatterSpeed / outwardLength : 0.0f) * outward + shardCarry * (carryScale * Random::Range(0.6f, 1.0f)),
            .angularVelocity = angularVelocity + spin,
        });
    }

    Engine::MoveConstraintsToPieces(registry, entity, shards);
    registry.Remove<Component::BreakableComponent>(entity);
    registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = entity});
}

static constexpr int32_t MAX_SPLIT = 8;

static bool CanSplit(entt::entity entity, const Engine::SystemRegistry& registry)
{
    const auto* breakable = registry.TryGet<Component::BreakableComponent>(entity);
    const auto* mesh = registry.TryGet<Component::ProceduralMeshComponent>(entity);
    return breakable && !breakable->brokenModelId.IsValid() && breakable->splitCount > 1 && mesh && std::holds_alternative<Assets::BoxParams>(mesh->params);
}

static void ApplySplit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const BreakPayload& payload)
{
    ZoneScoped;
    const entt::entity entity = payload.entity;
    if (!registry.Valid(entity) || !CanSplit(entity, registry)) { return; }
    const Component::BreakableComponent breakable = registry.Get<Component::BreakableComponent>(entity);
    const Component::ProceduralMeshComponent mesh = registry.Get<Component::ProceduralMeshComponent>(entity);
    const Assets::BoxParams box = std::get<Assets::BoxParams>(mesh.params);
    const int32_t count = glm::min(breakable.splitCount, MAX_SPLIT);
    const float amplitude = glm::min(box.sizeX, box.sizeZ) * 0.6f;

    float cuts[MAX_SPLIT + 1];
    cuts[0] = 0.0f;
    cuts[count] = box.sizeY;
    for (int32_t i = 1; i < count; i++) { cuts[i] = box.sizeY * (static_cast<float>(i) + Random::Range(-0.25f, 0.25f)) / static_cast<float>(count); }

    const Transform world = Component::ComputeWorldTransform(registry, entity);
    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    glm::vec3 centerOfMass = world.translation;
    if (const auto* body = Component::FindBody(registry, entity)) {
        const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
        linearVelocity = physics.GetLinearVelocity(body->bodyID);
        angularVelocity = physics.GetAngularVelocity(body->bodyID);
        centerOfMass = physics.GetCenterOfMassPosition(body->bodyID);
    }
    const auto* sourceDesc = registry.TryGet<Component::PhysicsBodyDesc>(entity);
    const Component::PhysicsBodyDesc desc = sourceDesc ? *sourceDesc : Component::PhysicsBodyDesc{.layerOverride = Layers::DEBRIS};
    const auto* sourceFlags = registry.TryGet<Component::RenderFlagsComponent>(entity);
    const Component::RenderFlagsComponent flags = sourceFlags ? *sourceFlags : Component::RenderFlagsComponent{};
    const auto* sourceName = registry.TryGet<Component::NameComponent>(entity);
    const Core::InlineString<128> name = sourceName ? sourceName->name : Core::InlineString<128>("Split");
    const Vec3 carry = payload.impactVelocity * breakable.impactCarry;

    auto pieces = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), static_cast<size_t>(count));
    for (int32_t i = 0; i < count; i++) {
        Assets::BoxParams part = box;
        part.sizeY = cuts[i + 1] - cuts[i];
        part.fractureBottom = i == 0 ? box.fractureBottom : amplitude;
        part.fractureTop = i == count - 1 ? box.fractureTop : amplitude;
        part.fractureSeed = box.fractureSeed - static_cast<uint32_t>(i);

        const entt::entity piece = Engine::CreateSceneEntity(state, registry);
        registry.Add<Component::DoNotSerializeTag>(piece);
        registry.Add<Component::ShardTag>(piece);
        registry.GetMut<Component::NameComponent>(piece).name = Core::InlineString<128>::Format("%s %d", name.c_str(), i + 1);

        const glm::vec3 base = mesh.renderRotation * glm::vec3(0.0f, cuts[i], 0.0f);
        auto& transform = registry.GetMut<Component::TransformComponent>(piece);
        transform.translation = world.translation + world.rotation * (base * world.scale);
        transform.rotation = world.rotation;
        transform.scale = world.scale;
        transform.mobility = Component::Mobility::Movable;

        registry.Add<Component::ProceduralMeshComponent>(piece, Component::ProceduralMeshComponent{
            .params = part, .repeat = mesh.repeat, .material = mesh.material, .renderOffset = mesh.renderOffset, .renderRotation = mesh.renderRotation});
        registry.Set<Component::RenderFlagsComponent>(piece, flags);

        const glm::vec3 half{part.sizeX * 0.5f, part.sizeY * 0.5f, part.sizeZ * 0.5f};
        Component::PhysicsBodyDesc pieceDesc{
            .motionType = Component::PhysicsMotionType::Dynamic,
            .mass = desc.mass * part.sizeY / box.sizeY,
            .density = breakable.shardDensity,
            .friction = desc.friction,
            .restitution = desc.restitution,
            .motionQuality = Component::PhysicsMotionQuality::LinearCast,
            .layerOverride = desc.layerOverride,
        };
        // the jagged band above a cut is shared by both neighbours
        const float solidBottom = glm::min(part.fractureBottom, part.sizeY * 0.5f);
        const glm::vec3 solidHalf{half.x, (part.sizeY - solidBottom) * 0.5f, half.z};
        pieceDesc.shapes.PushBack(Component::PhysicsShapeDesc{
            .geometry = Component::BoxShape{solidHalf},
            .offset = mesh.renderOffset + mesh.renderRotation * glm::vec3(half.x, solidBottom + solidHalf.y, half.z),
            .rotation = mesh.renderRotation});
        registry.Add<Component::PhysicsBodyDesc>(piece, pieceDesc);

        const glm::vec3 offset = transform.translation + world.rotation * ((mesh.renderOffset + mesh.renderRotation * half) * world.scale) - centerOfMass;
        const float offsetLength = glm::length(offset);
        registry.Add<Component::SetVelocityRequest>(piece, Component::SetVelocityRequest{
            .linearVelocity = linearVelocity + glm::cross(angularVelocity, offset) + (offsetLength > 1e-4f ? breakable.scatterSpeed / offsetLength : 0.0f) * offset + carry * Random::Range(0.6f, 1.0f),
            .angularVelocity = angularVelocity + Random::UnitVector() * (breakable.scatterSpin * Random::Range(0.5f, 1.0f)),
        });
        pieces.PushBack(piece);
    }

    Engine::MoveConstraintsToPieces(registry, entity, pieces);
    registry.Remove<Component::BreakableComponent>(entity);
    registry.PushCommand({.type = Engine::CommandType::DestroyEntity, .entity = entity});
}

bool Break(Engine::EngineContext* ctx, entt::entity entity, Engine::SystemRegistry& registry, Vec3 impactVelocity, const Vec3* impactPoint)
{
    if (CanSplit(entity, registry)) {
        registry.RunExclusive<&ApplySplit>(BreakPayload{.entity = entity, .impactVelocity = impactVelocity, .impactPoint = impactPoint ? *impactPoint : Vec3(0.0f), .bHasImpactPoint = impactPoint != nullptr});
        return true;
    }
    if (!FindBrokenModel(ctx, entity, registry)) { return false; }
    registry.RunExclusive<&ApplyBreak>(BreakPayload{
        .entity = entity,
        .impactVelocity = impactVelocity,
        .impactPoint = impactPoint ? *impactPoint : Vec3(0.0f),
        .bHasImpactPoint = impactPoint != nullptr,
    });
    return true;
}
} // Ballance

namespace Ballance::Component
{
void BreakableRuntime::OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity)
{
    ReleaseBreakableRuntime(&registry.Assets(), registry.GetMut<BreakableRuntime>(entity));
}
} // Ballance::Component
