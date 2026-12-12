//
// Created by William on 2026-10-17.
//

#include "breakable_systems.h"

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>

#include <tracy/Tracy.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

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
#include "engine/include/engine_context.h"
#include "assets/resources/physics/physics_collider_asset.h"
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

void UpdateLooseShatter(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    auto view = registry.View<Component::LooseShatterComponent>();
    if (view.size() == 0) { return; }

    const float dt = state->timeFrame->deltaTime;
    for (const auto& [entity, loose] : view.each()) {
        const entt::entity hold = loose.hold.Get(state, registry);
        const auto* constraint = hold != entt::null ? registry.TryGet<Component::ConstraintRuntime>(hold) : nullptr;
        if (!constraint || !constraint->bReleased) { continue; }
        const auto* run = registry.TryGet<Component::LooseShatterRuntime>(entity);
        registry.Set<Component::LooseShatterRuntime>(entity, Component::LooseShatterRuntime{.looseTime = (run ? run->looseTime : 0.0f) + dt});
    }

    const Physics::PhysicsWorld& physicsWorld = registry.Service<Physics::PhysicsWorld>();
    auto isStatic = [&](entt::entity entity) {
        const auto* body = entity != entt::null ? Component::FindBody(registry, entity) : nullptr;
        return !body || physicsWorld.GetBodyState(body->bodyID).motionType == Physics::MotionType::Static;
    };
    const Engine::ContactIndex& contacts = registry.Service<Engine::ContactIndex>();
    auto landed = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), view.size());
    for (const auto& [entity, loose] : view.each()) {
        const auto* run = registry.TryGet<Component::LooseShatterRuntime>(entity);
        if (!run || run->looseTime < loose.grace) { continue; }
        for (const Engine::Contact& contact : contacts.ContactsOf(entity)) {
            if (contact.bNew && isStatic(contact.other)) {
                landed.PushBack(entity);
                break;
            }
        }
    }
    for (const entt::entity entity : landed) { Break(ctx, entity, registry); }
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

        const glm::vec3 offset = position - centerOfMass;
        const glm::vec3 outward = offset - glm::vec3(0.0f, glm::min(offset.y, 0.0f), 0.0f);
        const float outwardLength = glm::length(outward);
        const glm::vec3 shardCarry = offset.y < 0.0f ? glm::vec3(carry.x, glm::max(carry.y, 0.0f), carry.z) : carry;
        float carryScale = 1.0f;
        if (payload.bHasImpactPoint && breakable->impactRadius > 0.0f) {
            const float d = glm::length(position - payload.impactPoint) / breakable->impactRadius;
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

bool Break(Engine::EngineContext* ctx, entt::entity entity, Engine::SystemRegistry& registry, Vec3 impactVelocity, const Vec3* impactPoint)
{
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
