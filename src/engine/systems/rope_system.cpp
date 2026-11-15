//
// Created by William on 2026-11-09.
//

#include "rope_system.h"

#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <tracy/Tracy.hpp>

#include "assets/resources/model/static_model.h"
#include "core/containers/arena_fixed_vector.h"
#include "core/types/math.h"
#include "engine/asset_loader.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/render_components.h"
#include "engine/components/physics/constraint_component.h"
#include "engine/components/physics/rope_component.h"
#include "engine/components/render/static_mesh_component.h"
#include "engine/material_manager.h"
#include "engine/resources/light/tri_light_store.h"
#include "engine/resources/model/deform_store.h"
#include "engine/resources/model/instance_store.h"
#include "engine/resources/model/model_store.h"
#include "engine/systems/command_queue.h"
#include "engine/systems/scene_system.h"
#include "physics/physics_world.h"
#include "utils/logging/log.h"

namespace Engine
{
static constexpr Vec3 UP{0.0f, 1.0f, 0.0f};
static constexpr uint32_t CURVE_STEPS = 8;

using RopePoints = Core::InlineVector<Vec3, Component::RopeComponent::MAX_LINKS + 1>;

static Vec3 WorldPoint(const SystemRegistry& registry, entt::entity entity, const Vec3& point)
{
    if (entity == entt::null) { return point; }
    const Transform world = Component::ComputeWorldTransform(registry, entity);
    return world.translation + world.rotation * point;
}

static uint32_t LinkCount(const Component::RopeComponent& rope, float length)
{
    return glm::clamp(static_cast<uint32_t>(std::ceil(length / glm::max(rope.segmentLength, 0.05f))), 1u, Component::RopeComponent::MAX_LINKS);
}

static RopePoints SampleSag(const Vec3& a, const Vec3& b, float sag, uint32_t count)
{
    constexpr uint32_t FINE = 128;
    const Vec3 chord = b - a;
    const Vec3 level{chord.x, 0.0f, chord.z};
    const Vec3 down = glm::length(level) > 1e-3f ? Vec3(0.0f, -1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f);
    const auto at = [&](float t) { return a + chord * t + down * (4.0f * sag * t * (1.0f - t)); };

    float arc[FINE + 1];
    arc[0] = 0.0f;
    for (uint32_t i = 1; i <= FINE; ++i) {
        arc[i] = arc[i - 1] + glm::length(at(static_cast<float>(i) / FINE) - at(static_cast<float>(i - 1) / FINE));
    }
    RopePoints points;
    points.PushBack(a);
    uint32_t j = 0;
    for (uint32_t i = 1; i < count; ++i) {
        const float target = arc[FINE] * static_cast<float>(i) / static_cast<float>(count);
        while (j < FINE - 1 && arc[j + 1] < target) { ++j; }
        const float span = arc[j + 1] - arc[j];
        const float f = span > 1e-6f ? (target - arc[j]) / span : 0.0f;
        points.PushBack(at((static_cast<float>(j) + f) / FINE));
    }
    points.PushBack(b);
    return points;
}

static float PolylineLength(const RopePoints& points)
{
    float total = 0.0f;
    for (uint32_t i = 1; i < points.Size(); ++i) { total += glm::length(points[i] - points[i - 1]); }
    return total;
}

static RopePoints SagPoints(const Vec3& a, const Vec3& b, float length, uint32_t count)
{
    if (length <= glm::length(b - a) || count < 2) { return SampleSag(a, b, 0.0f, count); }
    float low = 0.0f;
    float high = length;
    for (int i = 0; i < 24; ++i) {
        const float mid = 0.5f * (low + high);
        (PolylineLength(SampleSag(a, b, mid, count)) < length ? low : high) = mid;
    }
    return SampleSag(a, b, high, count);
}

static void ResizeSegments(SystemRegistry& registry, entt::entity rope, const Component::RopeComponent& component, Component::RopeRuntime& run, uint32_t count)
{
    while (run.segments.Size() > count) {
        registry.PushCommand({.type = CommandType::DestroyEntity, .entity = run.segments.Back()});
        run.segments.PopBack();
    }
    const auto* stable = registry.TryGet<Component::StableIdComponent>(rope);
    while (run.segments.Size() < count) {
        const entt::entity segment = registry.Create();
        registry.Add<Component::DoNotSerializeTag>(segment);
        registry.Add<Component::TransformComponent>(segment);
        registry.GetMut<Component::TransformComponent>(segment).mobility = Component::Mobility::Movable;
        if (stable) { registry.Add<Component::StableIdProxyRuntime>(segment, Component::StableIdProxyRuntime{.id = stable->id}); }
        registry.Add<Component::StaticMeshComponent>(segment, Component::StaticMeshComponent{.modelId = component.segmentModel});
        run.segments.PushBack(segment);
    }
}

static void PlaceSegment(SystemRegistry& registry, entt::entity segment, const Vec3& start, const Vec3& end, const Quat& rotation, float radius)
{
    if (!registry.Valid(segment)) { return; }
    auto& transform = registry.GetMut<Component::TransformComponent>(segment);
    transform.translation = start;
    transform.rotation = rotation;
    transform.scale = Vec3(radius, glm::length(end - start), radius);
    registry.Set<Component::DirtyTransformRequest>(segment);
}

static uint32_t PlaceCurve(SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run, uint32_t first, const RopePoints& points,
                           Quat frame)
{
    const int spans = static_cast<int>(points.Size()) - 1;
    if (spans < 1 || first >= Component::RopeComponent::MAX_PIECES) { return 0; }
    const auto control = [&](int k) {
        if (k < 0) { return 2.0f * points[0] - points[1]; }
        if (k > spans) { return 2.0f * points[spans] - points[spans - 1]; }
        return points[k];
    };

    Vec3 fine[Component::RopeComponent::MAX_LINKS * CURVE_STEPS + 1];
    float arc[Component::RopeComponent::MAX_LINKS * CURVE_STEPS + 1];
    uint32_t fineCount = 1;
    fine[0] = points[0];
    arc[0] = 0.0f;
    for (int i = 0; i < spans; ++i) {
        const Vec3 p0 = control(i - 1);
        const Vec3 p1 = control(i);
        const Vec3 p2 = control(i + 1);
        const Vec3 p3 = control(i + 2);
        for (uint32_t s = 1; s <= CURVE_STEPS; ++s) {
            const float t = static_cast<float>(s) / CURVE_STEPS;
            const Vec3 p = 0.5f * (2.0f * p1 + (p2 - p0) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * (t * t) + (3.0f * p1 - p0 - 3.0f * p2 + p3) * (t * t * t));
            arc[fineCount] = arc[fineCount - 1] + glm::length(p - fine[fineCount - 1]);
            fine[fineCount++] = p;
        }
    }

    const float total = arc[fineCount - 1];
    const uint32_t count = glm::clamp(static_cast<uint32_t>(std::lround(total / glm::max(2.0f * rope.radius, 0.01f))), 1u, Component::RopeComponent::MAX_PIECES - first);
    if (run.segments.Size() < first + count) { ResizeSegments(registry, entity, rope, run, first + count); }

    Vec3 start = fine[0];
    Vec3 previous = frame * UP;
    uint32_t j = 0;
    for (uint32_t k = 1; k <= count; ++k) {
        const float target = total * static_cast<float>(k) / static_cast<float>(count);
        while (j < fineCount - 2 && arc[j + 1] < target) { ++j; }
        const float span = arc[j + 1] - arc[j];
        const Vec3 end = glm::mix(fine[j], fine[j + 1], span > 1e-6f ? glm::clamp((target - arc[j]) / span, 0.0f, 1.0f) : 0.0f);
        const float pieceLength = glm::length(end - start);
        const Vec3 direction = pieceLength > 1e-5f ? (end - start) / pieceLength : previous;
        frame = glm::normalize(glm::rotation(previous, direction) * frame);
        previous = direction;
        PlaceSegment(registry, run.segments[first + k - 1], start, end, frame, rope.radius);
        start = end;
    }
    return count;
}

static Vec3 JointTangent(const RopePoints& points, uint32_t i, const Vec3& fallback)
{
    const auto direction = [](const Vec3& d) {
        const float length = glm::length(d);
        return length > 1e-6f ? d / length : Vec3(0.0f);
    };
    Vec3 sum{0.0f};
    if (i > 0) { sum += direction(points[i] - points[i - 1]); }
    if (i + 1 < points.Size()) { sum += direction(points[i + 1] - points[i]); }
    const float length = glm::length(sum);
    return length > 1e-5f ? sum / length : fallback;
}

static void PushPose(SystemRegistry& registry, const Component::RopeComponent& rope, const Component::RopeRuntime& run, uint32_t section, const RopePoints& points, Quat frame)
{
    const uint32_t slot = run.deformSlots[section];
    if (slot == DeformStore::INVALID_SLOT || points.Size() < 2) { return; }
    DeformJoint joints[Component::RopeComponent::MAX_LINKS + 1];
    Vec3 previous = frame * UP;
    float arc = 0.0f;
    for (uint32_t i = 0; i < points.Size(); ++i) {
        const Vec3 tangent = JointTangent(points, i, previous);
        frame = glm::normalize(glm::rotation(previous, tangent) * frame);
        previous = tangent;
        if (i > 0) { arc += glm::length(points[i] - points[i - 1]); }
        joints[i] = DeformJoint{.position = Vec4(points[i], arc), .rotation = Vec4(frame.x, frame.y, frame.z, frame.w)};
    }
    Vec3 boxMin = points[0];
    Vec3 boxMax = points[0];
    float longest = 0.0f;
    for (uint32_t i = 1; i < points.Size(); ++i) {
        boxMin = glm::min(boxMin, points[i]);
        boxMax = glm::max(boxMax, points[i]);
        longest = glm::max(longest, glm::length(points[i] - points[i - 1]));
    }
    const Vec3 pad{rope.radius + 0.25f * longest};
    boxMin -= pad;
    boxMax += pad;
    const Vec4 sphere(0.5f * (boxMin + boxMax), 0.5f * glm::length(boxMax - boxMin));
    DeformStore& store = registry.ServiceMut<DeformStore>();
    store.SubmitPose(slot, Core::Span<const DeformJoint>(joints, points.Size()), rope.radius);
    store.SetBounds(slot, sphere, boxMin, boxMax);
    const InstanceStore::Range& instances = run.instances[section];
    for (uint32_t i = 0; i < instances.count; ++i) {
        registry.ServiceMut<InstanceWorldBounds>().Set(instances.offset + i, sphere, registry.ServiceMut<InstanceBoundsChanges>());
    }
}

static void PlacePreview(SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run, const Vec3& a, const Vec3& b,
                         float length)
{
    if (!run.segments.IsEmpty() && a == run.lastA && b == run.lastB && length == run.lastLength) { return; }
    run.lastA = a;
    run.lastB = b;
    run.lastLength = length;

    const RopePoints points = SagPoints(a, b, length, LinkCount(rope, length));
    const Vec3 span = points[1] - points[0];
    const Quat frame = glm::length(span) > 1e-5f ? glm::rotation(UP, glm::normalize(span)) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
    ResizeSegments(registry, entity, rope, run, PlaceCurve(registry, entity, rope, run, 0, points, frame));
}

static uint32_t CutJoint(const Component::RopeComponent& rope, uint32_t count)
{
    return glm::clamp(static_cast<uint32_t>(std::lround(rope.cutAt * static_cast<float>(count))), 1u, count - 1);
}

static void RequestTemplates(SystemRegistry& registry, const Component::RopeComponent& rope, Component::RopeRuntime& run, uint32_t count)
{
    const uint32_t cut = count > 1 ? CutJoint(rope, count) : 0;
    const uint32_t linkCounts[3]{count, cut, count - cut};
    for (uint32_t i = 0; i < (count > 1 ? 3u : 1u); ++i) {
        if (run.templates[i].IsValid()) { continue; }
        run.templates[i] = registry.Assets().LoadProceduralModel(Assets::TubeParams{.linkCount = static_cast<int32_t>(linkCounts[i]), .sides = rope.sides, .ringsPerLink = rope.ringsPerLink}.Normalized());
    }
}

static bool IsSplit(const Component::RopeComponent& rope, const Component::RopeRuntime& run)
{
    const uint32_t count = run.links.Size();
    return run.bCut && count > 1 && !run.joints[CutJoint(rope, count)].IsValid();
}

static void ReleaseSection(SystemRegistry& registry, Component::RopeRuntime& run, uint32_t section)
{
    registry.ServiceMut<InstanceStore>().ReleaseAndFree(&registry.ServiceMut<MaterialManager>(), &registry.ServiceMut<TriLightStore>(), run.instances[section]);
    registry.ServiceMut<DeformStore>().Free(run.deformSlots[section]);
}

static void CreateSectionInstance(SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run, uint32_t section, Assets::StaticModel* model)
{
    MaterialManager& materials = registry.ServiceMut<MaterialManager>();
    TriLightStore& triLights = registry.ServiceMut<TriLightStore>();
    InstanceStore& instances = registry.ServiceMut<InstanceStore>();
    ModelStore& models = registry.ServiceMut<ModelStore>();
    if (!run.modelRange.IsValid()) {
        run.modelRange = models.Allocate(1, false);
        if (!run.modelRange.IsValid()) { return; }
        models.SetModel(run.modelRange.offset, {Mat4(1.0f), Mat4(1.0f)});
    }
    const Assets::MaterialID material = materials.DoesMutableMaterialExist(rope.material) ? rope.material : materials.GetDefaultMaterialID();
    const InstanceStore::Range range = instances.AllocateSingleMeshRange(&materials, &triLights, model, material, run.modelRange.offset, false);
    if (!range.IsValid()) { return; }
    instances.SetDeformIndex(range, &triLights, run.deformSlots[section]);
    const auto* stable = registry.TryGet<Component::StableIdComponent>(entity);
    instances.SetRenderState(range, &triLights, true, instances[range.offset].flags, stable ? stable->id.id : Component::StableIdComponent::NO_ID);
    run.instances[section] = range;
}

static bool AllocateSections(SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run)
{
    DeformStore& store = registry.ServiceMut<DeformStore>();
    const bool bSplit = IsSplit(rope, run);
    if (bSplit) { ReleaseSection(registry, run, 0); }
    bool bAllocated = false;
    for (uint32_t i = bSplit ? 1u : 0u; i < (bSplit ? 3u : 1u); ++i) {
        if (run.instances[i].IsValid() || !run.templates[i].IsValid()) { continue; }
        Assets::StaticModel* model = registry.Assets().GetModel(run.templates[i]);
        if (!model || model->modelLoadState != Assets::StaticModel::ModelLoadState::Loaded) { continue; }
        const auto* tube = std::get_if<Assets::TubeParams>(&model->proceduralParams);
        if (!tube || model->modelData.meshes.Size() == 0 || model->modelData.meshes[0].primitiveProperties.Size() == 0) { continue; }
        if (run.deformSlots[i] == DeformStore::INVALID_SLOT) {
            const Assets::PrimitiveProperty& primitive = model->modelData.meshes[0].primitiveProperties[0];
            run.deformSlots[i] = store.Allocate(Assets::TubeLodVertexCount(*tube, 0), static_cast<uint32_t>(model->modelData.vertexPositionAllocation.offset / sizeof(VertexPosition)),
                                                primitive.boundingBoxMin, primitive.boundingBoxMax);
            if (run.deformSlots[i] == DeformStore::INVALID_SLOT) { continue; }
            bAllocated = true;
        }
        CreateSectionInstance(registry, entity, rope, run, i, model);
    }
    return bAllocated;
}

static bool BuildChain(Physics::PhysicsWorld& physics, const Component::RopeComponent& rope, Component::RopeRuntime& run, const Component::ConstraintRuntime& joint, const Vec3& a,
                       const Vec3& b)
{
    const float length = joint.distanceMax;
    const uint32_t count = LinkCount(rope, length);
    const RopePoints points = SagPoints(a, b, length, count);
    Physics::BodyHandle links[Component::RopeComponent::MAX_LINKS];
    Physics::ConstraintHandle joints[Component::RopeComponent::MAX_LINKS + 1];
    const Physics::RopeDesc desc{
        .points = Core::Span<const Vec3>(points.Data(), points.Size()),
        .bodyA = joint.bodyA,
        .bodyB = joint.bodyB,
        .radius = rope.radius,
        .mass = rope.mass,
        .maxBend = rope.bendRadius > 0.0f ? 2.0f * std::atan(length / static_cast<float>(count) / (2.0f * rope.bendRadius)) : 0.0f,
        .layer = rope.layer,
    };
    if (!physics.CreateRope(desc, Core::Span<Physics::BodyHandle>(links, count), Core::Span<Physics::ConstraintHandle>(joints, count + 1))) { return false; }

    for (uint32_t i = 0; i < count; ++i) {
        run.links.PushBack(links[i]);
        run.linkLengths.PushBack(glm::length(points[i + 1] - points[i]));
    }
    for (uint32_t i = 0; i <= count; ++i) { run.joints.PushBack(joints[i]); }
    run.pinnedA = joint.bodyA;
    run.pinnedB = joint.bodyB;
    run.lastLength = -1.0f;
    return true;
}

static void LinkEnds(const Physics::PhysicsWorld& physics, const Component::RopeRuntime& run, uint32_t i, Vec3& start, Vec3& end, Quat& rotation)
{
    const Mat4 transform = physics.GetCenterOfMassTransform(run.links[i]);
    const float half = 0.5f * run.linkLengths[i];
    start = Vec3(transform * Vec4(0.0f, -half, 0.0f, 1.0f));
    end = Vec3(transform * Vec4(0.0f, half, 0.0f, 1.0f));
    rotation = glm::normalize(glm::quat_cast(Mat3(transform)));
}

static void Repin(Physics::PhysicsWorld& physics, Component::RopeRuntime& run, bool bEndB, Physics::BodyHandle body)
{
    const uint32_t link = bEndB ? run.links.Size() - 1 : 0;
    Vec3 start;
    Vec3 end;
    Quat rotation;
    LinkEnds(physics, run, link, start, end, rotation);
    Physics::ConstraintHandle& pin = bEndB ? run.joints.Back() : run.joints[0];
    physics.DestroyConstraint(pin);
    pin = physics.CreateConstraint(Physics::ConstraintDesc{.type = Physics::ConstraintType::Point, .bodyA = run.links[link], .bodyB = body, .point = bEndB ? end : start, .bDebugDraw = false});
    (bEndB ? run.pinnedB : run.pinnedA) = body;
}

static void UpdateChain(SystemRegistry& registry, entt::entity entity, Physics::PhysicsWorld& physics, const Component::RopeComponent& rope, Component::RopeRuntime& run,
                        const Component::ConstraintRuntime& joint)
{
    const uint32_t count = run.links.Size();
    bool bMoved = run.segments.IsEmpty();
    for (const Physics::BodyHandle link : run.links) { bMoved |= physics.IsAwake(link); }
    if (!joint.bReleased) {
        if (joint.bodyA.IsValid() && joint.bodyA != run.pinnedA) { Repin(physics, run, false, joint.bodyA); }
        if (joint.bodyB.IsValid() && joint.bodyB != run.pinnedB) { Repin(physics, run, true, joint.bodyB); }
    }
    else if (!run.bCut) {
        run.bCut = true;
        bMoved = true;
        const bool bEndsKept = registry.Valid(joint.entityA) && (joint.entityB == entt::null || registry.Valid(joint.entityB));
        if (bEndsKept && count > 1) {
            const uint32_t cut = CutJoint(rope, count);
            physics.DestroyConstraint(run.joints[cut]);
            run.joints[cut] = Physics::ConstraintHandle::INVALID;
        }
    }

    bMoved |= AllocateSections(registry, entity, rope, run);
    if (!bMoved) { return; }

    const bool bSplit = IsSplit(rope, run);
    uint32_t used = 0;
    uint32_t piece = 0;
    RopePoints points;
    Quat frame{1.0f, 0.0f, 0.0f, 0.0f};
    const uint32_t cut = count > 1 ? CutJoint(rope, count) : 0;
    const auto flush = [&] {
        const uint32_t slot = bSplit ? 1 + glm::min(piece, 1u) : 0;
        const uint32_t links = slot == 0 ? count : (slot == 1 ? cut : count - cut);
        const bool bTube = points.Size() == links + 1;
        if (bTube) { PushPose(registry, rope, run, slot, points, frame); }
        if (!bTube || !run.instances[slot].IsValid()) { used += PlaceCurve(registry, entity, rope, run, used, points, frame); }
        ++piece;
    };
    for (uint32_t i = 0; i < count; ++i) {
        Vec3 start;
        Vec3 end;
        Quat rotation;
        LinkEnds(physics, run, i, start, end, rotation);
        if (i == 0 || !physics.IsConstraintAlive(run.joints[i])) {
            if (i > 0) { flush(); }
            points.Clear();
            points.PushBack(start);
            frame = rotation;
        }
        points.PushBack(end);
    }
    flush();
    ResizeSegments(registry, entity, rope, run, used);
}

void UpdateRopes(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    ZoneScoped;
    auto ropes = registry.View<Component::RopeComponent>();
    if (ropes.size() == 0) { return; }
    auto entities = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), ropes.size());
    for (const entt::entity entity : ropes) { entities.PushBack(entity); }

    const bool bRunning = IsRunning(state);
    Physics::PhysicsWorld& physics = registry.ServiceMut<Physics::PhysicsWorld>();
    for (const entt::entity entity : entities) {
        if (!registry.Has<Component::RopeRuntime>(entity)) { registry.Add<Component::RopeRuntime>(entity, Component::RopeRuntime{}); }
        const auto& rope = registry.Get<Component::RopeComponent>(entity);
        auto& run = registry.GetMut<Component::RopeRuntime>(entity);
        const auto* constraint = registry.TryGet<Component::ConstraintComponent>(entity);
        const auto* joint = registry.TryGet<Component::ConstraintRuntime>(entity);
        if (!constraint || constraint->type != Physics::ConstraintType::Distance) {
            ResizeSegments(registry, entity, rope, run, 0);
            continue;
        }
        if (!run.links.IsEmpty()) {
            if (joint) { UpdateChain(registry, entity, physics, rope, run, *joint); }
            continue;
        }

        const bool bResolved = joint && joint->bHasFrame && registry.Valid(joint->entityA) && (joint->entityB == entt::null || registry.Valid(joint->entityB));
        if (bResolved && joint->bReleased) {
            ResizeSegments(registry, entity, rope, run, 0);
            continue;
        }
        Vec3 a;
        Vec3 b;
        float length;
        if (bResolved) {
            a = WorldPoint(registry, joint->entityA, joint->pointA);
            b = WorldPoint(registry, joint->entityB, joint->pointB);
            length = joint->distanceMax;
            if (bRunning && !run.bChainFailed && joint->bodyA.IsValid()) {
                if (BuildChain(physics, rope, run, *joint, a, b)) {
                    RequestTemplates(registry, rope, run, run.links.Size());
                    UpdateChain(registry, entity, physics, rope, run, *joint);
                    continue;
                }
                run.bChainFailed = true;
                LOG_WARN(Engine, "Rope has no chain: the physics world is out of bodies or constraints");
            }
        }
        else {
            const Transform frame = Component::ComputeWorldTransform(registry, entity);
            a = frame.translation;
            b = frame.translation + frame.rotation * constraint->distanceEnd;
            length = constraint->distanceMax >= 0.0f ? constraint->distanceMax : glm::length(b - a);
        }
        PlacePreview(registry, entity, rope, run, a, b, glm::max(length, glm::length(b - a)));
    }
}
} // Engine
