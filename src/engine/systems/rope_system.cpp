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
#include "engine/components/physics/physics_components.h"
#include "engine/components/physics/rope_component.h"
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

using RopePoints = Core::InlineVector<Vec3, Component::RopeComponent::MAX_LINKS + 1>;

static Vec3 WorldPoint(const SystemRegistry& registry, entt::entity entity, const Vec3& point)
{
    if (entity == entt::null) { return point; }
    const Transform world = Component::ComputeWorldTransform(registry, entity);
    return world.translation + world.rotation * point;
}

static Vec3 RenderPoint(const EngineState* state, const SystemRegistry& registry, entt::entity entity, const Vec3& point)
{
    if (entity == entt::null) { return point; }
    const Transform world = Component::ComputeInterpolatedWorldTransform(registry, entity, state->physics.interpolationAlpha);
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

static bool CatenaryPoints(const Vec3& a, const Vec3& b, float length, uint32_t count, RopePoints& points)
{
    const Vec3 level{b.x - a.x, 0.0f, b.z - a.z};
    const double h = glm::length(level);
    const double v = b.y - a.y;
    const double l = length;
    if (h < 1e-3 || l * l - v * v <= h * h * (1.0 + 1e-6)) { return false; }
    const double ratio = std::sqrt(l * l - v * v) / h;
    double low = 1e-6;
    double high = 50.0;
    for (int i = 0; i < 64; ++i) {
        const double mid = 0.5 * (low + high);
        (std::sinh(mid) / mid < ratio ? low : high) = mid;
    }
    const double c = h / (2.0 * high);
    const double x0 = 0.5 * h - c * std::atanh(v / l);
    const double s0 = std::sinh(-x0 / c);
    const double y0 = std::cosh(-x0 / c);
    const Vec3 across = level / static_cast<float>(h);
    points.Clear();
    points.PushBack(a);
    for (uint32_t i = 1; i < count; ++i) {
        const double s = l * static_cast<double>(i) / static_cast<double>(count);
        const double x = x0 + c * std::asinh(s / c + s0);
        const double y = c * (std::cosh((x - x0) / c) - y0);
        points.PushBack(a + across * static_cast<float>(x) + Vec3(0.0f, static_cast<float>(y), 0.0f));
    }
    points.PushBack(b);
    return true;
}

static RopePoints SagPoints(const Vec3& a, const Vec3& b, float length, uint32_t count)
{
    if (length <= glm::length(b - a) || count < 2) { return SampleSag(a, b, 0.0f, count); }
    RopePoints catenary;
    if (CatenaryPoints(a, b, length, count, catenary)) { return catenary; }
    float low = 0.0f;
    float high = length;
    for (int i = 0; i < 24; ++i) {
        const float mid = 0.5f * (low + high);
        (PolylineLength(SampleSag(a, b, mid, count)) < length ? low : high) = mid;
    }
    return SampleSag(a, b, high, count);
}

using PathPoints = Core::InlineVector<Vec3, 192>;

static bool IsClamped(const Vec3& exit)
{
    return glm::dot(exit, exit) > 1e-6f;
}

static bool ClampsA(const Component::RopeComponent& rope)
{
    return !rope.bJoinEnds && IsClamped(rope.exitA);
}

static bool ClampsB(const Component::RopeComponent& rope)
{
    return !rope.bFreeEnd && !rope.bJoinEnds && IsClamped(rope.exitB);
}

static PathPoints Fillet(const PathPoints& corners, float radius, float keepA, float keepB)
{
    constexpr float ARC_STEP = 0.2f;
    PathPoints path;
    path.PushBack(corners[0]);
    const uint32_t last = corners.Size() - 1;
    for (uint32_t i = 1; i < last; ++i) {
        const Vec3 corner = corners[i];
        const Vec3 toPrevious = corners[i - 1] - corner;
        const Vec3 toNext = corners[i + 1] - corner;
        const float legPrevious = glm::length(toPrevious);
        const float legNext = glm::length(toNext);
        if (radius <= 0.0f || legPrevious < 1e-4f || legNext < 1e-4f) {
            path.PushBack(corner);
            continue;
        }
        const Vec3 u = toPrevious / legPrevious;
        const Vec3 v = toNext / legNext;
        const float half = 0.5f * std::acos(glm::clamp(glm::dot(u, v), -1.0f, 1.0f));
        const float maxPrevious = i == 1 ? legPrevious - keepA : 0.5f * legPrevious;
        const float maxNext = i + 1 == last ? legNext - keepB : 0.5f * legNext;
        const float trim = half < 1e-3f || half > 0.5f * glm::pi<float>() - 1e-3f ? 0.0f : glm::min(radius / std::tan(half), glm::min(maxPrevious, maxNext));
        if (trim < 1e-4f) {
            path.PushBack(corner);
            continue;
        }
        const Vec3 centre = corner + glm::normalize(u + v) * (trim / std::cos(half));
        const Vec3 from = corner + u * trim - centre;
        const Vec3 axis = glm::normalize(glm::cross(from, corner + v * trim - centre));
        const float turn = glm::pi<float>() - 2.0f * half;
        const uint32_t steps = glm::max(2u, static_cast<uint32_t>(std::ceil(turn / ARC_STEP)));
        for (uint32_t k = 0; k <= steps && !path.IsFull(); ++k) { path.PushBack(centre + glm::angleAxis(turn * static_cast<float>(k) / static_cast<float>(steps), axis) * from); }
    }
    if (!path.IsFull()) { path.PushBack(corners[last]); }
    return path;
}

static RopePoints Resample(const PathPoints& path, uint32_t count)
{
    float total = 0.0f;
    for (uint32_t i = 1; i < path.Size(); ++i) { total += glm::length(path[i] - path[i - 1]); }
    RopePoints points;
    points.PushBack(path[0]);
    uint32_t segment = 1;
    float walked = 0.0f;
    for (uint32_t i = 1; i < count; ++i) {
        const float target = total * static_cast<float>(i) / static_cast<float>(count);
        float span = glm::length(path[segment] - path[segment - 1]);
        while (segment + 1 < path.Size() && walked + span < target) {
            walked += span;
            ++segment;
            span = glm::length(path[segment] - path[segment - 1]);
        }
        const float f = span > 1e-6f ? glm::clamp((target - walked) / span, 0.0f, 1.0f) : 0.0f;
        points.PushBack(glm::mix(path[segment - 1], path[segment], f));
    }
    points.PushBack(path.Back());
    return points;
}

static RopePoints LayPoints(const Component::RopeComponent& rope, const Transform& frame, const Vec3& a, const Vec3& b, float length, uint32_t count)
{
    const bool bClampA = ClampsA(rope);
    const bool bClampB = ClampsB(rope);
    if ((rope.initialPath.IsEmpty() && !bClampA && !bClampB) || count < 2) { return SagPoints(a, b, length, count); }
    const float lead = rope.segmentLength + rope.bendRadius;
    PathPoints corners;
    corners.PushBack(a);
    if (bClampA) { corners.PushBack(a + frame.rotation * glm::normalize(rope.exitA) * lead); }
    for (const Vec3& point : rope.initialPath) { corners.PushBack(frame.translation + frame.rotation * point); }
    if (bClampB) { corners.PushBack(b + frame.rotation * glm::normalize(rope.exitB) * lead); }
    corners.PushBack(b);
    return Resample(Fillet(corners, rope.bendRadius, bClampA ? rope.segmentLength : 0.0f, bClampB ? rope.segmentLength : 0.0f), count);
}

static float InitialPathLength(const Component::RopeComponent& rope, const Transform& frame, const Vec3& a, const Vec3& b)
{
    float length = 0.0f;
    Vec3 previous = a;
    for (const Vec3& point : rope.initialPath) {
        const Vec3 world = frame.translation + frame.rotation * point;
        length += glm::length(world - previous);
        previous = world;
    }
    return length + glm::length(b - previous);
}

static bool SamePath(const Component::RopeComponent& rope, const Component::RopeRuntime& run)
{
    if (rope.initialPath.Size() != run.lastInitialPath.Size()) { return false; }
    for (uint32_t i = 0; i < rope.initialPath.Size(); ++i) {
        if (rope.initialPath[i] != run.lastInitialPath[i]) { return false; }
    }
    return true;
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

static const Assets::TubeParams* TemplateTube(SystemRegistry& registry, Assets::StaticModelHandle handle)
{
    const Assets::StaticModel* model = handle.IsValid() ? registry.Assets().GetModel(handle) : nullptr;
    return model ? std::get_if<Assets::TubeParams>(&model->proceduralParams) : nullptr;
}

static void SetLodShape(SystemRegistry& registry, const Component::RopeComponent& rope, const Component::RopeRuntime& run, uint32_t section, const RopePoints& points)
{
    const Assets::TubeParams* tube = TemplateTube(registry, run.templates[section]);
    if (!tube) { return; }
    float longest = 0.0f;
    float bend = 0.0f;
    for (uint32_t i = 1; i < points.Size(); ++i) {
        const Vec3 span = points[i] - points[i - 1];
        longest = glm::max(longest, glm::length(span));
        if (i + 1 < points.Size()) {
            const Vec3 next = points[i + 1] - points[i];
            const float lengths = glm::length(span) * glm::length(next);
            if (lengths > 1e-12f) { bend = glm::max(bend, std::acos(glm::clamp(glm::dot(span, next) / lengths, -1.0f, 1.0f))); }
        }
    }
    float errors[LOD_COUNT];
    for (uint32_t l = 0; l < LOD_COUNT; ++l) {
        const float spacing = static_cast<float>(tube->LodRingStep(l)) / static_cast<float>(tube->RingsPerLink());
        const float sides = rope.radius * (1.0f - std::cos(glm::pi<float>() / static_cast<float>(tube->LodSides(l))));
        errors[l] = glm::max(sides, longest * bend * spacing * spacing * 0.125f);
    }
    Vec3 shape[DeformStore::MAX_LOD_POINTS];
    const uint32_t stride = (points.Size() + DeformStore::MAX_LOD_POINTS - 3) / (DeformStore::MAX_LOD_POINTS - 1);
    uint32_t count = 0;
    for (uint32_t i = 0; i + 1 < points.Size(); i += glm::max(stride, 1u)) { shape[count++] = points[i]; }
    shape[count++] = points.Back();
    registry.ServiceMut<DeformStore>().SetLodShape(run.deformSlots[section], errors, Core::Span<const Vec3>(shape, count));
}

static void PushPose(SystemRegistry& registry, const Component::RopeComponent& rope, const Component::RopeRuntime& run, uint32_t section, const RopePoints& points, Quat frame,
                     bool bStill)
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
    store.SetBounds(slot, sphere, boxMin, boxMax);
    SetLodShape(registry, rope, run, section, points);
    store.SubmitPose(slot, Core::Span<const DeformJoint>(joints, points.Size()), rope.radius, bStill);
    const InstanceStore::Range& instances = run.instances[section];
    for (uint32_t i = 0; i < instances.count; ++i) {
        registry.ServiceMut<InstanceWorldBounds>().Set(instances.offset + i, sphere, registry.ServiceMut<InstanceBoundsChanges>());
    }
}

static uint32_t CutJoint(const Component::RopeComponent& rope, uint32_t count)
{
    return glm::clamp(static_cast<uint32_t>(std::lround(rope.cutAt * static_cast<float>(count))), 1u, count - 1);
}

static uint64_t JointBit(uint32_t joint)
{
    return 1ull << (joint - 1);
}

static bool IsSplit(const Component::RopeComponent& rope, const Component::RopeRuntime& run)
{
    const uint32_t count = run.links.Size();
    return count > 1 && (run.cutJoints & JointBit(CutJoint(rope, count))) != 0;
}

static Assets::MaterialID RopeMaterial(const MaterialManager& materials, const Component::RopeComponent& rope)
{
    return materials.DoesMutableMaterialExist(rope.material) ? rope.material : materials.GetDefaultMaterialID();
}

static void ReleaseInstance(SystemRegistry& registry, Component::RopeRuntime& run, uint32_t section)
{
    registry.ServiceMut<InstanceStore>().ReleaseAndFree(&registry.ServiceMut<MaterialManager>(), &registry.ServiceMut<TriLightStore>(), run.instances[section]);
}

static void ReleaseSection(SystemRegistry& registry, Component::RopeRuntime& run, uint32_t section)
{
    ReleaseInstance(registry, run, section);
    registry.ServiceMut<DeformStore>().Free(run.deformSlots[section]);
}

static void ReleaseTemplate(SystemRegistry& registry, Component::RopeRuntime& run, uint32_t section)
{
    ReleaseSection(registry, run, section);
    if (run.templates[section].IsValid()) { registry.Assets().UnloadModel(run.templates[section]); }
    run.templates[section] = Assets::StaticModelHandle::INVALID;
}

static void ReleasePending(SystemRegistry& registry, Component::RopeRuntime& run)
{
    if (run.pendingTemplate.IsValid()) { registry.Assets().UnloadModel(run.pendingTemplate); }
    run.pendingTemplate = Assets::StaticModelHandle::INVALID;
}

static void ReleaseAll(SystemRegistry& registry, Component::RopeRuntime& run)
{
    for (uint32_t i = 0; i < 3; ++i) { ReleaseTemplate(registry, run, i); }
    ReleasePending(registry, run);
    registry.ServiceMut<ModelStore>().Free(run.modelRange);
}

static Assets::TubeParams TubeFor(const Component::RopeComponent& rope, uint32_t links)
{
    return Assets::TubeParams{.linkCount = static_cast<int32_t>(links), .sides = rope.sides, .ringsPerLink = rope.ringsPerLink}.Normalized();
}

static bool IsTube(SystemRegistry& registry, Assets::StaticModelHandle handle, const Assets::TubeParams& params)
{
    const Assets::TubeParams* tube = TemplateTube(registry, handle);
    return tube && tube->linkCount == params.linkCount && tube->sides == params.sides && tube->ringsPerLink == params.ringsPerLink;
}

static void SetTemplate(SystemRegistry& registry, const Component::RopeComponent& rope, Component::RopeRuntime& run, uint32_t section, uint32_t links)
{
    const Assets::TubeParams params = TubeFor(rope, links);
    if (IsTube(registry, run.templates[section], params)) { return; }
    ReleaseTemplate(registry, run, section);
    run.templates[section] = registry.Assets().LoadProceduralModel(params);
}

static void StagePreviewTemplate(SystemRegistry& registry, const Component::RopeComponent& rope, Component::RopeRuntime& run, uint32_t links)
{
    const Assets::TubeParams params = TubeFor(rope, links);
    if (!run.templates[0].IsValid() || IsTube(registry, run.templates[0], params)) {
        ReleasePending(registry, run);
        SetTemplate(registry, rope, run, 0, links);
        return;
    }
    if (!IsTube(registry, run.pendingTemplate, params)) {
        ReleasePending(registry, run);
        run.pendingTemplate = registry.Assets().LoadProceduralModel(params);
    }
    const Assets::StaticModel* pending = registry.Assets().GetModel(run.pendingTemplate);
    if (pending && pending->modelLoadState == Assets::StaticModel::ModelLoadState::NotLoaded) { return; }
    ReleaseTemplate(registry, run, 0);
    run.templates[0] = run.pendingTemplate;
    run.pendingTemplate = Assets::StaticModelHandle::INVALID;
}

static void RequestTemplates(SystemRegistry& registry, const Component::RopeComponent& rope, Component::RopeRuntime& run, uint32_t count)
{
    ReleasePending(registry, run);
    SetTemplate(registry, rope, run, 0, count);
    if (count < 2) { return; }
    const uint32_t cut = CutJoint(rope, count);
    SetTemplate(registry, rope, run, 1, cut);
    SetTemplate(registry, rope, run, 2, count - cut);
}

static void CreateSectionInstance(SystemRegistry& registry, entt::entity entity, Component::RopeRuntime& run, uint32_t section, Assets::StaticModel* model, Assets::MaterialID material)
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
    const Assets::MaterialID material = RopeMaterial(registry.Service<MaterialManager>(), rope);
    bool bCreated = false;
    for (uint32_t i = bSplit ? 1u : 0u; i < (bSplit ? 3u : 1u); ++i) {
        if (run.instances[i].IsValid() && registry.Service<InstanceStore>()[run.instances[i].offset].materialID != material) { ReleaseInstance(registry, run, i); }
        if (run.instances[i].IsValid() || !run.templates[i].IsValid()) { continue; }
        Assets::StaticModel* model = registry.Assets().GetModel(run.templates[i]);
        if (!model || model->modelLoadState != Assets::StaticModel::ModelLoadState::Loaded) { continue; }
        const auto* tube = std::get_if<Assets::TubeParams>(&model->proceduralParams);
        if (!tube || model->modelData.meshes.Size() == 0 || model->modelData.meshes[0].primitiveProperties.Size() == 0) { continue; }
        if (run.deformSlots[i] == DeformStore::INVALID_SLOT) {
            const Assets::PrimitiveProperty& primitive = model->modelData.meshes[0].primitiveProperties[0];
            uint32_t lodVertexCounts[LOD_COUNT];
            for (uint32_t l = 0; l < LOD_COUNT; ++l) { lodVertexCounts[l] = Assets::TubeLodVertexCount(*tube, l); }
            const bool bLocal = model->modelData.bLocalLodIndices && model->modelData.lodIndices.Size() > 0;
            run.deformSlots[i] = store.Allocate(lodVertexCounts, bLocal ? &model->modelData.lodIndices[0] : nullptr,
                                                static_cast<uint32_t>(model->modelData.vertexPositionAllocation.offset / sizeof(VertexPosition)),
                                                primitive.boundingBoxMin, primitive.boundingBoxMax);
            if (run.deformSlots[i] == DeformStore::INVALID_SLOT) { continue; }
        }
        CreateSectionInstance(registry, entity, run, i, model, material);
        bCreated |= run.instances[i].IsValid();
    }
    return bCreated;
}

static bool NeedsPose(const SystemRegistry& registry, const Component::RopeRuntime& run)
{
    const DeformStore& store = registry.Service<DeformStore>();
    for (const uint32_t slot : run.deformSlots) {
        if (slot != DeformStore::INVALID_SLOT && store.NeedsPose(slot)) { return true; }
    }
    return false;
}

static void UpdatePreview(SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run, const Transform& frame, const Vec3& a,
                          const Vec3& b, float length)
{
    StagePreviewTemplate(registry, rope, run, LinkCount(rope, length));
    const Assets::TubeParams* tube = TemplateTube(registry, run.templates[0]);
    if (!tube) { return; }
    const auto count = static_cast<uint32_t>(tube->linkCount);
    const bool bCreated = AllocateSections(registry, entity, rope, run);
    const bool bStill = !bCreated && a == run.lastA && b == run.lastB && length == run.lastLength && rope.radius == run.lastRadius && SamePath(rope, run);
    if (bStill && !NeedsPose(registry, run)) { return; }
    run.lastA = a;
    run.lastB = b;
    run.lastLength = length;
    run.lastRadius = rope.radius;
    run.lastInitialPath = rope.initialPath;

    const RopePoints points = LayPoints(rope, frame, a, b, length, count);
    const Vec3 span = points[1] - points[0];
    const Quat start = glm::length(span) > 1e-5f ? glm::rotation(UP, glm::normalize(span)) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
    PushPose(registry, rope, run, 0, points, start, bStill);
}

static constexpr float SPAN_DAMPING = 0.98f;
static constexpr uint32_t SPAN_ITERATIONS = 24;
static constexpr float SPAN_MAX_STEP = 1.0f / 30.0f;
static constexpr float SPAN_TAUT_SLACK = 0.03f;

static void UpdateSpan(const EngineState* state, SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run,
                       const Component::RopeSpanRuntime& span)
{
    constexpr uint32_t N = Component::RopeRuntime::SPAN_POINTS;
    const float length = glm::max(span.length, glm::length(span.b - span.a));
    if (!run.bSpan) {
        const RopePoints rest = SagPoints(span.a, span.b, length, N - 1);
        for (uint32_t i = 0; i < N; ++i) {
            run.spanPoints[i] = rest[i];
            run.spanPrevious[i] = rest[i];
        }
        run.bSpan = true;
    }

    const float dt = glm::min(state->timeFrame->deltaTime, SPAN_MAX_STEP);
    const Vec3 gravity = -UP * (9.81f * dt * dt);
    for (uint32_t i = 1; i + 1 < N; ++i) {
        const Vec3 current = run.spanPoints[i];
        run.spanPoints[i] += (current - run.spanPrevious[i]) * SPAN_DAMPING + gravity;
        run.spanPrevious[i] = current;
    }
    run.spanPoints[0] = run.spanPrevious[0] = span.a;
    run.spanPoints[N - 1] = run.spanPrevious[N - 1] = span.b;

    const float rest = span.length / static_cast<float>(N - 1);
    for (uint32_t iteration = 0; iteration < SPAN_ITERATIONS; ++iteration) {
        for (uint32_t i = 0; i + 1 < N; ++i) {
            const Vec3 delta = run.spanPoints[i + 1] - run.spanPoints[i];
            const float distance = glm::length(delta);
            if (distance < 1e-6f) { continue; }
            const Vec3 correction = delta * ((distance - rest) / distance);
            const bool bPinnedA = i == 0;
            const bool bPinnedB = i + 2 == N;
            if (bPinnedA && bPinnedB) { continue; }
            if (bPinnedA) { run.spanPoints[i + 1] -= correction; }
            else if (bPinnedB) { run.spanPoints[i] += correction; }
            else {
                run.spanPoints[i] += correction * 0.5f;
                run.spanPoints[i + 1] -= correction * 0.5f;
            }
        }
    }

    const float tautness = 1.0f - glm::clamp((span.length - glm::length(span.b - span.a)) / glm::max(span.length * SPAN_TAUT_SLACK, 1e-4f), 0.0f, 1.0f);
    if (tautness > 0.0f) {
        for (uint32_t i = 1; i + 1 < N; ++i) {
            const Vec3 straight = glm::mix(span.a, span.b, static_cast<float>(i) / static_cast<float>(N - 1));
            run.spanPoints[i] = glm::mix(run.spanPoints[i], straight, tautness);
        }
    }

    StagePreviewTemplate(registry, rope, run, LinkCount(rope, length));
    const Assets::TubeParams* tube = TemplateTube(registry, run.templates[0]);
    if (!tube) { return; }
    AllocateSections(registry, entity, rope, run);
    PathPoints path;
    for (uint32_t i = 0; i < N; ++i) { path.PushBack(run.spanPoints[i]); }
    const RopePoints points = Resample(path, static_cast<uint32_t>(tube->linkCount));
    const Vec3 first = points[1] - points[0];
    const Quat start = glm::length(first) > 1e-5f ? glm::rotation(UP, glm::normalize(first)) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
    PushPose(registry, rope, run, 0, points, start, false);
}

static Vec3 ToPinFrame(const Physics::PhysicsWorld& physics, Physics::BodyHandle body, const Vec3& world)
{
    return body.IsValid() ? Vec3(glm::inverse(physics.GetCenterOfMassTransform(body)) * Vec4(world, 1.0f)) : world;
}

static bool PinPoint(const Physics::PhysicsWorld& physics, Physics::BodyHandle body, const Vec3& point, Vec3& world)
{
    if (!body.IsValid()) {
        world = point;
        return true;
    }
    if (physics.GetUserData(body) == 0) { return false; }
    world = Vec3(physics.GetCenterOfMassTransform(body) * Vec4(point, 1.0f));
    return true;
}

static void Retether(Physics::PhysicsWorld& physics, Component::RopeRuntime& run)
{
    physics.DestroyConstraint(run.tether);
    run.tether = Physics::ConstraintHandle::INVALID;
    Vec3 a;
    Vec3 b;
    if (!run.bPinA || !run.bPinB || run.bLoop || run.cutJoints != 0 || !run.pinnedA.IsValid()) { return; }
    if (!PinPoint(physics, run.pinnedA, run.pinPointA, a) || !PinPoint(physics, run.pinnedB, run.pinPointB, b)) { return; }
    run.tether = physics.CreateConstraint(Physics::ConstraintDesc{
        .type = Physics::ConstraintType::Distance,
        .bodyA = run.pinnedA,
        .bodyB = run.pinnedB,
        .point = a,
        .distancePointB = b,
        .distanceMax = glm::max(run.tetherLength, glm::length(b - a)),
        .bDebugDraw = false,
    });
}

static bool BuildChain(const SystemRegistry& registry, Physics::PhysicsWorld& physics, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run,
                       const Component::ConstraintRuntime& joint, const Transform& frame, const Vec3& a, const Vec3& b, const Vec3& authoredB,
                       const Component::RopePoseRequest* saved)
{
    const float length = joint.distanceMax;
    const uint32_t count = LinkCount(rope, length);
    const bool bSaved = saved && saved->links.Size() == count;
    const bool bGoneA = Component::IsEndGone(registry, joint.endA, joint.entityA);
    const bool bGoneB = Component::IsEndGone(registry, joint.endB, joint.entityB);
    const RopePoints points = bSaved || bGoneA || bGoneB ? LayPoints(rope, frame, frame.translation, authoredB, length, count) : LayPoints(rope, frame, a, b, length, count);
    Physics::BodyHandle links[Component::RopeComponent::MAX_LINKS];
    Physics::ConstraintHandle joints[Component::RopeComponent::MAX_LINKS + 1];
    const Physics::RopeDesc desc{
        .points = Core::Span<const Vec3>(points.Data(), points.Size()),
        .poses = bSaved ? Core::Span<const Physics::BodyPose>(saved->links.Data(), count) : Core::Span<const Physics::BodyPose>(),
        .cutJoints = bSaved ? saved->cutJoints : 0,
        .bPinA = !bGoneA && !rope.bJoinEnds,
        .bPinB = !bGoneB && !rope.bFreeEnd && !rope.bJoinEnds,
        .anchorA = a,
        .anchorB = b,
        .bodyA = bGoneA || rope.bJoinEnds ? Physics::BodyHandle{} : joint.bodyA,
        .bodyB = bGoneB || rope.bFreeEnd || rope.bJoinEnds ? Physics::BodyHandle{} : joint.bodyB,
        .bClampA = ClampsA(rope),
        .bClampB = ClampsB(rope),
        .bLoop = rope.bJoinEnds && count > 1,
        .collisionGroup = static_cast<uint32_t>(entt::to_integral(entity)),
        .radius = rope.radius,
        .mass = rope.mass,
        .damping = rope.damping,
        .maxBend = rope.bendRadius > 0.0f ? 2.0f * std::atan(length / static_cast<float>(count) / (2.0f * rope.bendRadius)) : 0.0f,
        .layer = rope.layer,
        .bAwake = !bSaved,
    };
    if (!physics.CreateRope(desc, Core::Span<Physics::BodyHandle>(links, count), Core::Span<Physics::ConstraintHandle>(joints, count + 1))) { return false; }

    for (uint32_t i = 0; i < count; ++i) {
        run.links.PushBack(links[i]);
        run.linkLengths.PushBack(glm::length(points[i + 1] - points[i]));
    }
    for (uint32_t i = 0; i <= count; ++i) { run.joints.PushBack(joints[i]); }
    run.pinnedA = desc.bodyA;
    run.pinnedB = desc.bodyB;
    run.bPinA = desc.bPinA;
    run.bPinB = desc.bPinB;
    run.bClampA = desc.bClampA;
    run.bClampB = desc.bClampB;
    run.bLoop = desc.bLoop;
    run.pinPointA = ToPinFrame(physics, desc.bodyA, desc.anchorA);
    run.pinPointB = ToPinFrame(physics, desc.bodyB, desc.anchorB);
    run.lastLength = -1.0f;
    run.bMoved = bSaved;
    run.cutJoints = desc.cutJoints;
    run.tetherLength = 0.0f;
    for (const float linkLength : run.linkLengths) { run.tetherLength += linkLength; }
    Retether(physics, run);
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
    pin = physics.PinRopeEnd(run.links[link], body, bEndB ? end : start, glm::normalize(end - start), bEndB ? run.bClampB : run.bClampA);
    (bEndB ? run.pinnedB : run.pinnedA) = body;
    (bEndB ? run.pinPointB : run.pinPointA) = ToPinFrame(physics, body, bEndB ? end : start);
    Retether(physics, run);
}

static constexpr float TAUT_FROM = 0.97f;

static void PushChainPose(SystemRegistry& registry, const Physics::PhysicsWorld& physics, const Component::RopeComponent& rope, const Component::RopeRuntime& run, bool bStill)
{
    const uint32_t count = run.links.Size();
    const bool bSplit = IsSplit(rope, run);
    uint32_t piece = 0;
    RopePoints points;
    Quat frame{1.0f, 0.0f, 0.0f, 0.0f};
    const uint32_t cut = count > 1 ? CutJoint(rope, count) : 0;
    Vec3 first{0.0f};
    Vec3 tautA{0.0f};
    Vec3 tautB{0.0f};
    float taut = 0.0f;
    if (run.tether.IsValid() && run.tetherLength > 0.0f && PinPoint(physics, run.pinnedA, run.pinPointA, tautA) && PinPoint(physics, run.pinnedB, run.pinPointB, tautB)) {
        taut = glm::clamp((glm::length(tautB - tautA) / run.tetherLength - TAUT_FROM) / (1.0f - TAUT_FROM), 0.0f, 1.0f);
    }
    float arc = 0.0f;
    const auto flush = [&] {
        const uint32_t slot = bSplit ? 1 + glm::min(piece, 1u) : 0;
        const uint32_t links = slot == 0 ? count : (slot == 1 ? cut : count - cut);
        if (points.Size() == links + 1) { PushPose(registry, rope, run, slot, points, frame, bStill); }
        ++piece;
    };
    for (uint32_t i = 0; i < count; ++i) {
        Vec3 start;
        Vec3 end;
        Quat rotation;
        LinkEnds(physics, run, i, start, end, rotation);
        if (i == 0 && run.bPinA) { PinPoint(physics, run.pinnedA, run.pinPointA, start); }
        if (i + 1 == count && run.bPinB) { PinPoint(physics, run.pinnedB, run.pinPointB, end); }
        if (i == 0) { first = start; }
        if (i + 1 == count && run.bLoop) { end = first; }
        if (taut > 0.0f) {
            start = glm::mix(start, glm::mix(tautA, tautB, arc / run.tetherLength), taut);
            arc += run.linkLengths[i];
            end = glm::mix(end, glm::mix(tautA, tautB, arc / run.tetherLength), taut);
        }
        if (i == 0 || (run.cutJoints & JointBit(i)) != 0) {
            if (i > 0) { flush(); }
            points.Clear();
            points.PushBack(start);
            frame = rotation;
        }
        points.PushBack(end);
    }
    flush();
}

static bool IsHeld(const EngineState* state, SystemRegistry& registry, const Component::RopeComponent& rope)
{
    if (!rope.hold.stableId.IsValid()) { return false; }
    const entt::entity hold = rope.hold.Get(state, registry);
    const auto* joint = hold != entt::null ? registry.TryGet<Component::ConstraintRuntime>(hold) : nullptr;
    return joint && !joint->bReleased;
}

static bool UpdateWelds(Physics::PhysicsWorld& physics, Component::RopeRuntime& run, const Component::ConstraintRuntime& joint, bool bHeld)
{
    if (!run.welds.IsEmpty() && (!bHeld || joint.bReleased)) {
        for (const Physics::ConstraintHandle weld : run.welds) { physics.DestroyConstraint(weld); }
        run.welds.Clear();
        run.bHoldReleased = true;
        for (const Physics::BodyHandle link : run.links) { physics.Activate(link); }
        return true;
    }
    if (run.welds.IsEmpty() && bHeld && !run.bHoldReleased && !joint.bReleased && joint.bodyA.IsValid()) {
        for (const Physics::BodyHandle link : run.links) {
            const Vec3 point = Vec3(physics.GetCenterOfMassTransform(link)[3]);
            run.welds.PushBack(physics.CreateConstraint(Physics::ConstraintDesc{.type = Physics::ConstraintType::Fixed, .bodyA = link, .bodyB = joint.bodyA, .point = point, .bDebugDraw = false}));
        }
    }
    return false;
}

static void UpdateChain(SystemRegistry& registry, entt::entity entity, Physics::PhysicsWorld& physics, const Component::RopeComponent& rope, Component::RopeRuntime& run,
                        const Component::ConstraintRuntime& joint, bool bHeld)
{
    const uint32_t count = run.links.Size();
    bool bMoved = UpdateWelds(physics, run, joint, bHeld);
    for (const Physics::BodyHandle link : run.links) { bMoved |= physics.IsAwake(link); }
    if (!joint.bReleased) {
        if (run.bPinA && joint.bodyA.IsValid() && joint.bodyA != run.pinnedA) { Repin(physics, run, false, joint.bodyA); }
        if (run.bPinB && joint.bodyB.IsValid() && joint.bodyB != run.pinnedB) { Repin(physics, run, true, joint.bodyB); }
    }
    else if (run.tether.IsValid()) {
        physics.DestroyConstraint(run.tether);
        run.tether = Physics::ConstraintHandle::INVALID;
    }
    if (joint.bReleased && run.cutJoints == 0 && count > 1 && !Component::IsEndGone(registry, joint.endA, joint.entityA) &&
        !Component::IsEndGone(registry, joint.endB, joint.entityB)) {
        const uint32_t cut = CutJoint(rope, count);
        physics.DestroyConstraint(run.joints[cut]);
        run.joints[cut] = Physics::ConstraintHandle::INVALID;
        run.cutJoints |= JointBit(cut);
        bMoved = true;
        for (const Physics::BodyHandle link : run.links) { physics.Activate(link); }
    }
    run.bMoved |= bMoved;

    bMoved |= AllocateSections(registry, entity, rope, run);
    if (!bMoved && !NeedsPose(registry, run)) { return; }
    PushChainPose(registry, physics, rope, run, !bMoved);
}

static void UpdateEndFollowers(const EngineState* state, SystemRegistry& registry, const Physics::PhysicsWorld& physics)
{
    for (auto [entity, follow, transform] : registry.View<Component::RopeEndFollowComponent, Engine::Mut<Component::TransformComponent>>().each()) {
        const entt::entity ropeEntity = follow.rope.Get(state, registry);
        const auto* run = ropeEntity != entt::null ? registry.TryGet<Component::RopeRuntime>(ropeEntity) : nullptr;
        if (!run) { continue; }
        Quat rotation;
        if (run->bPulleyEnds) {
            rotation = run->pulleyEnd[follow.bEndB ? 1 : 0];
        }
        else {
            if (run->links.IsEmpty()) { continue; }
            const Physics::BodyHandle link = follow.bEndB ? run->links.Back() : run->links[0];
            if (!physics.IsAwake(link)) { continue; }
            rotation = glm::normalize(glm::quat_cast(Mat3(physics.GetCenterOfMassTransform(link))));
            if (follow.bEndB) { rotation = rotation * glm::angleAxis(glm::pi<float>(), Vec3(1.0f, 0.0f, 0.0f)); }
        }
        const Quat parent = Component::ComputeWorldTransform(registry, entity).rotation * glm::inverse(transform.rotation);
        transform.rotation = glm::normalize(glm::inverse(parent) * rotation);
        registry.Set<Component::DirtyTransformRequest>(entity);
    }
}

static constexpr uint32_t PULLEY_SPAN_POINTS = 16;

static Quat WheelFrame(const Vec3& axle)
{
    Vec3 up = UP - axle * glm::dot(UP, axle);
    up = glm::length(up) > 1e-3f ? glm::normalize(up) : glm::normalize(glm::cross(axle, Vec3(1.0f, 0.0f, 0.0f)));
    return glm::normalize(glm::quat_cast(Mat3(glm::cross(up, axle), up, axle)));
}

/** The joint's frame once physics has built it, the authored points before that. */
static bool PulleyPoints(const EngineState* state, SystemRegistry& registry, entt::entity entity, const Component::ConstraintComponent& constraint,
                         const Component::ConstraintRuntime* joint, Vec3& a, Vec3& b, Vec3& fixedA, Vec3& fixedB)
{
    if (joint && joint->bHasFrame) {
        if (joint->bReleased || !registry.Valid(joint->entityA) || !registry.Valid(joint->entityB)) { return false; }
        a = RenderPoint(state, registry, joint->entityA, joint->pointA);
        b = RenderPoint(state, registry, joint->entityB, joint->pointB);
        fixedA = joint->pulleyFixedA;
        fixedB = joint->pulleyFixedB;
        return true;
    }
    const entt::entity entityA = constraint.bodyA.Get(state, registry);
    const entt::entity entityB = constraint.bodyB.Get(state, registry);
    if (entityA == entt::null || entityB == entt::null) { return false; }
    const Transform frame = Component::ComputeWorldTransform(registry, entity);
    a = WorldPoint(registry, entityA, constraint.pulleyBodyPointA);
    b = WorldPoint(registry, entityB, constraint.pulleyBodyPointB);
    fixedA = frame.translation + frame.rotation * constraint.pulleyFixedA;
    fixedB = frame.translation + frame.rotation * constraint.pulleyFixedB;
    return true;
}

static constexpr float DANGLE_DAMPING = 0.6f;
static constexpr float DANGLE_MIN_LENGTH = 0.4f;

static Vec3 SwingDangle(Component::RopeRuntime& run, uint32_t i, const Vec3& pivot, float dt)
{
    Vec3 velocity = run.dangleVelocity[i];
    Vec3 end = run.dangleEnd[i];
    const Vec3 hang = end - pivot;
    if (glm::length(velocity) > 1e-3f || glm::length(Vec3(hang.x, 0.0f, hang.z)) > 1e-3f) {
        velocity -= UP * (9.81f * dt);
        end += velocity * dt;
    }
    const Vec3 offset = end - pivot;
    const float distance = glm::length(offset);
    if (distance > 1e-5f) {
        const Vec3 direction = offset / distance;
        end = pivot + direction * run.dangleLength[i];
        velocity -= direction * glm::dot(velocity, direction);
    }
    run.dangleVelocity[i] = velocity * std::exp(-DANGLE_DAMPING * dt);
    run.dangleEnd[i] = end;
    return end;
}

static bool DanglePoints(const EngineState* state, const SystemRegistry& registry, const Component::ConstraintRuntime* joint, float ratio, bool bRunning, Component::RopeRuntime& run,
                         Vec3& a, Vec3& b, Vec3& fixedA, Vec3& fixedB)
{
    if (!bRunning || !run.bPulleyRunning || !joint || !joint->bHasFrame) { return false; }
    const bool bGone[2] = {!registry.Valid(joint->entityA), !registry.Valid(joint->entityB)};
    if (!bGone[0] && !bGone[1]) { return false; }
    fixedA = joint->pulleyFixedA;
    fixedB = joint->pulleyFixedB;
    const Vec3 pivots[2] = {fixedA, fixedB};
    const Vec3 last[2] = {run.lastA, run.lastB};
    const entt::entity entities[2] = {joint->entityA, joint->entityB};
    const Vec3 points[2] = {joint->pointA, joint->pointB};
    const float weights[2] = {1.0f, ratio};
    Vec3* ends[2] = {&a, &b};
    for (uint32_t i = 0; i < 2; ++i) {
        if (!bGone[i]) { *ends[i] = RenderPoint(state, registry, entities[i], points[i]); }
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (!bGone[i]) { continue; }
        const uint32_t other = 1 - i;
        if (!run.bDangle[i]) {
            run.bDangle[i] = true;
            run.dangleEnd[i] = last[i];
            run.dangleVelocity[i] = Vec3(0.0f);
            run.dangleLength[i] = glm::length(last[i] - pivots[i]);
            run.dangleRope[i] = run.dangleLength[i] * weights[i] + glm::length(last[other] - pivots[other]) * weights[other];
        }
        if (!bGone[other]) {
            const float taken = glm::length(*ends[other] - pivots[other]) * weights[other];
            run.dangleLength[i] = glm::clamp((run.dangleRope[i] - taken) / weights[i], DANGLE_MIN_LENGTH, run.dangleLength[i]);
        }
        *ends[i] = SwingDangle(run, i, pivots[i], state->timeFrame->deltaTime);
    }
    return true;
}

/** Hook over wheel A, across to wheel B and down. Joints sit at fixed lengths from end A, so the rope travels through the wheels; slack sags the span. */
static void UpdatePulley(const EngineState* state, SystemRegistry& registry, entt::entity entity, const Component::RopeComponent& rope, Component::RopeRuntime& run,
                         const Component::ConstraintComponent& constraint, const Component::ConstraintRuntime* joint, bool bRunning)
{
    Vec3 a;
    Vec3 b;
    Vec3 fixedA;
    Vec3 fixedB;
    if (!PulleyPoints(state, registry, entity, constraint, joint, a, b, fixedA, fixedB) && !DanglePoints(state, registry, joint, constraint.pulleyRatio, bRunning, run, a, b, fixedA, fixedB)) {
        ReleaseAll(registry, run);
        run.bWheels = false;
        run.bPulleyEnds = false;
        run.bDangle[0] = false;
        run.bDangle[1] = false;
        return;
    }

    PathPoints corners;
    corners.PushBack(a);
    corners.PushBack(fixedA);
    corners.PushBack(fixedB);
    const PathPoints overA = Fillet(corners, rope.bendRadius, 0.0f, 0.0f);
    corners.Clear();
    corners.PushBack(fixedA);
    corners.PushBack(fixedB);
    corners.PushBack(b);
    const PathPoints overB = Fillet(corners, rope.bendRadius, 0.0f, 0.0f);
    const Vec3 spanStart = overA[overA.Size() - 2];
    const Vec3 spanEnd = overB[1];
    const float span = glm::length(spanEnd - spanStart);
    float lengthA = 0.0f;
    for (uint32_t i = 1; i + 1 < overA.Size(); ++i) { lengthA += glm::length(overA[i] - overA[i - 1]); }
    float lengthB = 0.0f;
    for (uint32_t i = 2; i < overB.Size(); ++i) { lengthB += glm::length(overB[i] - overB[i - 1]); }

    const bool bCapture = !bRunning || !run.bPulleyRunning;
    run.bPulleyRunning = bRunning;
    if (bCapture) { run.pulleyLength = lengthA + span + lengthB; }
    const float slack = glm::max(run.pulleyLength - (lengthA + span + lengthB), 0.0f);

    PathPoints path;
    for (uint32_t i = 0; i + 1 < overA.Size(); ++i) { path.PushBack(overA[i]); }
    if (slack > 1e-3f) {
        const RopePoints sag = SagPoints(spanStart, spanEnd, span + slack, PULLEY_SPAN_POINTS);
        for (uint32_t i = 1; i + 1 < sag.Size(); ++i) { path.PushBack(sag[i]); }
    }
    for (uint32_t i = 1; i < overB.Size(); ++i) { path.PushBack(overB[i]); }

    const Vec3 across = Vec3(fixedB.x - fixedA.x, 0.0f, fixedB.z - fixedA.z);
    run.bWheels = glm::length(across) > 1e-4f;
    const Vec3 toB = run.bWheels ? glm::normalize(across) : Vec3(0.0f);
    run.wheelCentre[0] = fixedA + (toB - UP) * rope.bendRadius;
    run.wheelCentre[1] = fixedB - (toB + UP) * rope.bendRadius;
    const float travel[2] = {glm::length(overA[1] - a), lengthA + span + slack};
    const Vec3 intoRope[2] = {overA[1] - a, overB[overB.Size() - 2] - b};
    for (uint32_t i = 0; i < 2; ++i) {
        run.pulleyEnd[i] = glm::length(intoRope[i]) > 1e-5f ? glm::rotation(UP, glm::normalize(intoRope[i])) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    run.bPulleyEnds = true;
    for (uint32_t i = 0; i < 2 && run.bWheels; ++i) {
        run.wheelFrame[i] = WheelFrame(glm::cross(UP, toB));
        run.wheelRadius[i] = glm::max(rope.bendRadius - rope.radius, 0.01f);
        run.wheelTravel[i] = travel[i];
        if (bCapture) { run.wheelRestTravel[i] = travel[i]; }
    }

    const float length = run.pulleyLength;
    StagePreviewTemplate(registry, rope, run, LinkCount(rope, length));
    const Assets::TubeParams* tube = TemplateTube(registry, run.templates[0]);
    if (!tube) { return; }
    const bool bCreated = AllocateSections(registry, entity, rope, run);
    const bool bStill = !bCreated && a == run.lastA && b == run.lastB && fixedA == run.lastFixedA && fixedB == run.lastFixedB && length == run.lastLength && rope.radius == run.lastRadius;
    if (bStill && !NeedsPose(registry, run)) { return; }
    run.lastA = a;
    run.lastB = b;
    run.lastFixedA = fixedA;
    run.lastFixedB = fixedB;
    run.lastLength = length;
    run.lastRadius = rope.radius;

    const RopePoints points = Resample(path, static_cast<uint32_t>(tube->linkCount));
    const Vec3 first = points[1] - points[0];
    const Quat start = glm::length(first) > 1e-5f ? glm::rotation(UP, glm::normalize(first)) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
    PushPose(registry, rope, run, 0, points, start, bStill);
}

static void UpdatePulleyWheels(const EngineState* state, SystemRegistry& registry)
{
    for (auto [entity, wheel, transform] : registry.View<Component::PulleyWheelComponent, Engine::Mut<Component::TransformComponent>>().each()) {
        const entt::entity ropeEntity = wheel.rope.Get(state, registry);
        const auto* run = ropeEntity != entt::null ? registry.TryGet<Component::RopeRuntime>(ropeEntity) : nullptr;
        if (!run || !run->bWheels) { continue; }
        const uint32_t i = wheel.bWheelB ? 1 : 0;
        Vec3 translation = transform.translation;
        Quat rotation;
        if (wheel.bSheave) {
            rotation = glm::angleAxis((run->wheelRestTravel[i] - run->wheelTravel[i]) / run->wheelRadius[i], Vec3(0.0f, 0.0f, 1.0f));
        }
        else {
            const Transform world = Component::ComputeWorldTransform(registry, entity);
            const Quat parentRotation = world.rotation * glm::inverse(transform.rotation);
            const Vec3 parentTranslation = world.translation - parentRotation * transform.translation;
            const Quat inverseParent = glm::inverse(parentRotation);
            translation = inverseParent * (run->wheelCentre[i] - parentTranslation);
            rotation = glm::normalize(inverseParent * run->wheelFrame[i]);
        }
        if (glm::length(translation - transform.translation) < 1e-5f && std::abs(glm::dot(rotation, transform.rotation)) > 1.0f - 1e-9f) { continue; }
        transform.translation = translation;
        transform.rotation = rotation;
        registry.Set<Component::DirtyTransformRequest>(entity);
    }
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
        if (constraint && constraint->type == Physics::ConstraintType::Pulley) {
            UpdatePulley(state, registry, entity, rope, run, *constraint, joint, bRunning);
            continue;
        }
        if (const auto* span = constraint ? nullptr : registry.TryGet<Component::RopeSpanRuntime>(entity)) {
            UpdateSpan(state, registry, entity, rope, run, *span);
            continue;
        }
        run.bSpan = false;
        if (!constraint || constraint->type != Physics::ConstraintType::Distance) {
            ReleaseAll(registry, run);
            continue;
        }
        if (!run.links.IsEmpty()) {
            if (joint) { UpdateChain(registry, entity, physics, rope, run, *joint, IsHeld(state, registry, rope)); }
            continue;
        }

        const bool bGoneA = joint && Component::IsEndGone(registry, joint->endA, joint->entityA);
        const bool bGoneB = joint && Component::IsEndGone(registry, joint->endB, joint->entityB);
        const bool bResolved = joint && joint->bResolved && joint->bHasFrame && (bGoneA || registry.Valid(joint->entityA)) &&
                               (bGoneB || joint->entityB == entt::null || registry.Valid(joint->entityB));
        const Transform frame = Component::ComputeWorldTransform(registry, entity);
        Vec3 a;
        Vec3 b;
        float length;
        if (bResolved) {
            const Vec3 authoredB = frame.translation + frame.rotation * constraint->distanceEnd;
            a = bGoneA ? frame.translation : WorldPoint(registry, joint->entityA, joint->pointA);
            b = bGoneB ? authoredB : WorldPoint(registry, joint->entityB, joint->pointB);
            length = joint->distanceMax;
            const bool bBound = (bGoneA || joint->bodyA.IsValid()) && (bGoneB || joint->entityB == entt::null || joint->bodyB.IsValid());
            if (bRunning && !run.bChainFailed && bBound) {
                const auto* saved = registry.TryGet<Component::RopePoseRequest>(entity);
                const bool bRestored = saved != nullptr;
                const bool bBuilt = BuildChain(registry, physics, entity, rope, run, *joint, frame, a, b, authoredB, saved);
                registry.Remove<Component::RopePoseRequest>(entity);
                if (bBuilt) {
                    RequestTemplates(registry, rope, run, run.links.Size());
                    UpdateChain(registry, entity, physics, rope, run, *joint, IsHeld(state, registry, rope));
                    if (bRestored) { PushChainPose(registry, physics, rope, run, true); }
                    continue;
                }
                run.bChainFailed = true;
                LOG_WARN(Engine, "Rope has no chain: the physics world is out of bodies or constraints");
            }
        }
        else {
            a = frame.translation;
            b = frame.translation + frame.rotation * constraint->distanceEnd;
            length = constraint->distanceMax >= 0.0f ? constraint->distanceMax : InitialPathLength(rope, frame, a, b);
        }
        UpdatePreview(registry, entity, rope, run, frame, a, b, glm::max(length, glm::length(b - a)));
    }
    UpdateEndFollowers(state, registry, physics);
    UpdatePulleyWheels(state, registry);
}
} // Engine
