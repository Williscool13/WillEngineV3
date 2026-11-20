//
// Created by William on 2026-11-19.
//

#include "skinned_mesh_system.h"

#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include <tracy/Tracy.hpp>

#include "assets/resources/model/skinned_model.h"
#include "core/containers/arena_fixed_vector.h"
#include "engine/asset_loader.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/components/common_components.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/core_components.h"
#include "engine/components/render/skinned_mesh_component.h"
#include "engine/material_manager.h"
#include "engine/resources/light/tri_light_store.h"
#include "engine/resources/model/deform_store.h"
#include "engine/resources/model/instance_store.h"
#include "engine/resources/model/model_store.h"
#include "engine/systems/render_systems_helpers.h"
#include "engine/systems/scene_system.h"
#include "utils/logging/log.h"

namespace Engine
{
static void ReleaseDraw(SystemRegistry& registry, Component::SkinnedMeshRuntime& run)
{
    registry.ServiceMut<InstanceStore>().ReleaseAndFree(&registry.ServiceMut<MaterialManager>(), &registry.ServiceMut<TriLightStore>(), run.instances);
    registry.ServiceMut<ModelStore>().Free(run.modelRange);
    for (uint32_t& slot : run.deformSlots) { registry.ServiceMut<DeformStore>().Free(slot); }
    run.deformSlots.Clear();
    run.bPosed = false;
    run.bSettling = false;
}

static void Release(SystemRegistry& registry, Component::SkinnedMeshRuntime& run)
{
    ReleaseDraw(registry, run);
    if (run.model.IsValid()) { registry.Assets().UnloadSkinnedModel(run.model); }
    run.model = Assets::SkinnedModelHandle::INVALID;
    run.bPosed = false;
}

static uint32_t PrimitiveCount(const Assets::StaticModelData& data)
{
    uint32_t count = 0;
    for (const Assets::MeshInformation& mesh : data.meshes) { count += static_cast<uint32_t>(mesh.primitiveProperties.Size()); }
    return count;
}

static bool SameOverrides(Core::Span<const Component::SkinnedMeshComponent::MaterialOverride> a, Core::Span<const Component::SkinnedMeshComponent::MaterialOverride> b)
{
    if (a.Size() != b.Size()) { return false; }
    for (size_t i = 0; i < a.Size(); ++i) {
        if (!(a[i] == b[i])) { return false; }
    }
    return true;
}

static bool CreateInstances(SystemRegistry& registry, entt::entity entity, const Component::SkinnedMeshComponent& component, Component::SkinnedMeshRuntime& run, const Assets::SkinnedModel& model,
                            const Mat4& world)
{
    run.materialOverrides = component.materialOverrides;
    const Assets::StaticModelData& data = model.modelData;
    const Assets::SkinData& skin = model.skin;
    const uint32_t count = PrimitiveCount(data);
    if (count == 0) { return false; }
    if (count > Component::SkinnedMeshRuntime::MAX_PRIMITIVES) {
        LOG_ERROR(Engine, "Skinned model '{}' has {} primitives, supported up to {}", model.name.c_str(), count, Component::SkinnedMeshRuntime::MAX_PRIMITIVES);
        return false;
    }

    MaterialManager& materials = registry.ServiceMut<MaterialManager>();
    TriLightStore& triLights = registry.ServiceMut<TriLightStore>();
    InstanceStore& instances = registry.ServiceMut<InstanceStore>();
    ModelStore& models = registry.ServiceMut<ModelStore>();
    DeformStore& deform = registry.ServiceMut<DeformStore>();

    const auto primitiveBase = static_cast<uint32_t>(data.primitiveAllocation.offset / sizeof(Primitive));
    const auto vertexBase = static_cast<uint32_t>(data.vertexPositionAllocation.offset / sizeof(VertexPosition));
    const uint32_t skinWords = Assets::SkinVertexStride(skin.influences) / sizeof(uint32_t);
    const auto skinBase = static_cast<uint32_t>(skin.skinAllocation.offset / sizeof(uint32_t));
    for (const Assets::MeshInformation& mesh : data.meshes) {
        for (const Assets::PrimitiveProperty& primitive : mesh.primitiveProperties) {
            const uint32_t local = primitive.index - primitiveBase;
            const Assets::SkinnedPrimitiveRange& range = skin.primitiveRanges[local];
            uint32_t lodVertexCounts[LOD_COUNT];
            for (uint32_t& lodCount : lodVertexCounts) { lodCount = range.vertexCount; }
            const uint32_t slot = deform.Allocate(lodVertexCounts, &data.lodIndices[local], vertexBase + range.vertexOffset, primitive.boundingBoxMin, primitive.boundingBoxMax);
            if (slot == DeformStore::INVALID_SLOT) { return false; }
            deform.SetSkin(slot, skinBase + range.vertexOffset * skinWords, skin.influences);
            run.deformSlots.PushBack(slot);
        }
    }

    run.modelRange = models.Allocate(1, WantsDynamicModel(registry, entity));
    if (!run.modelRange.IsValid()) { return false; }
    models.SetModel(run.modelRange.offset, {world, world});
    run.modelMatrix = world;
    run.instances = instances.Allocate(count);
    if (!run.instances.IsValid()) { return false; }

    uint32_t writeIndex = run.instances.offset;
    for (const Assets::MeshInformation& mesh : data.meshes) {
        for (const Assets::PrimitiveProperty& primitive : mesh.primitiveProperties) {
            const uint32_t slot = run.deformSlots[writeIndex - run.instances.offset];
            const Assets::MaterialID authored = primitive.materialIndex < 0 ? Assets::MaterialID::INVALID : component.GetMaterialOverride(static_cast<uint32_t>(primitive.materialIndex));
            Assets::MaterialID material = materials.GetDefaultMaterialID();
            if (authored.IsValid() && materials.DoesMutableMaterialExist(authored)) { material = authored; }
            else if (primitive.materialIndex >= 0) { material = materials.CreateSynthesizedMaterial(data.materials[primitive.materialIndex]); }
            instances.FillEntry(writeIndex, &materials, &triLights, model.name.c_str(), primitive, {
                                    .material = material,
                                    .modelSlot = run.modelRange.offset,
                                    .materialSlot = primitive.materialIndex,
                                    .modelPrimitiveOrdinal = writeIndex - run.instances.offset,
                                });
            instances.SetDeformIndex({writeIndex, 1}, &triLights, slot);
            ++writeIndex;
        }
    }
    const auto* stable = registry.TryGet<Component::StableIdComponent>(entity);
    instances.SetRenderState(run.instances, &triLights, true, instances[run.instances.offset].flags, stable ? stable->id.id : Component::StableIdComponent::NO_ID);
    return true;
}

struct PoseTransform
{
    Quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    Vec3 translation{0.0f};
    float scale{1.0f};
};

static PoseTransform Compose(const PoseTransform& parent, const PoseTransform& child)
{
    return {parent.rotation * child.rotation, parent.translation + parent.rotation * (parent.scale * child.translation), parent.scale * child.scale};
}

static uint32_t FindClip(const Assets::SkinData& skin, const Core::InlineString<64>& name)
{
    for (uint32_t i = 0; i < skin.clips.Size(); ++i) {
        if (name == Core::InlineString<64>(skin.clips[i].name)) { return i; }
    }
    return ~0u;
}

static void SampleChannel(const Assets::SkinData& skin, const Assets::AnimationChannel& channel, float time, PoseTransform& local)
{
    if (channel.keyCount == 0) { return; }
    const float* times = &skin.keyTimes[channel.keyOffset];
    uint32_t k0 = 0;
    uint32_t k1 = 0;
    float t = 0.0f;
    if (time >= times[channel.keyCount - 1]) {
        k0 = k1 = channel.keyCount - 1;
    }
    else if (time > times[0]) {
        k1 = static_cast<uint32_t>(std::upper_bound(times, times + channel.keyCount, time) - times);
        k0 = k1 - 1;
        const float span = times[k1] - times[k0];
        t = channel.interpolation == Assets::AnimationInterpolation::Step || span <= 0.0f ? 0.0f : (time - times[k0]) / span;
    }

    const float* values = &skin.keyValues[channel.valueOffset];
    if (channel.path == Assets::AnimationPath::Rotation) {
        const Quat q0(values[k0 * 4 + 3], values[k0 * 4 + 0], values[k0 * 4 + 1], values[k0 * 4 + 2]);
        const Quat q1(values[k1 * 4 + 3], values[k1 * 4 + 0], values[k1 * 4 + 1], values[k1 * 4 + 2]);
        local.rotation = glm::normalize(glm::slerp(q0, q1, t));
        return;
    }
    const Vec3 v = glm::mix(Vec3(values[k0 * 3 + 0], values[k0 * 3 + 1], values[k0 * 3 + 2]), Vec3(values[k1 * 3 + 0], values[k1 * 3 + 1], values[k1 * 3 + 2]), t);
    if (channel.path == Assets::AnimationPath::Translation) { local.translation = v; }
    else { local.scale = (v.x + v.y + v.z) / 3.0f; }
}

/**
 * The model's exported node pose with the clip applied at time, then palette[j] = joint world × inverse bind. Clip ~0u leaves the exported pose.
 */
static void PushPose(EngineContext* ctx, SystemRegistry& registry, Component::SkinnedMeshRuntime& run, const Assets::SkinnedModel& model, uint32_t clip, float time, bool bStill)
{
    const Assets::SkinData& skin = model.skin;
    const Core::HeapArray<Assets::Node>& nodes = model.modelData.nodes;
    const auto jointCount = static_cast<uint32_t>(skin.joints.Size());
    if (jointCount == 0 || jointCount > Assets::MAX_SKIN_JOINTS || nodes.Size() == 0) { return; }

    PoseTransform* poses = ctx->gameplayArena.Get().AllocArray<PoseTransform>(nodes.Size());
    for (size_t i = 0; i < nodes.Size(); ++i) {
        const Assets::Node& node = nodes[i];
        poses[i] = {node.localRotation, node.localTranslation, (node.localScale.x + node.localScale.y + node.localScale.z) / 3.0f};
    }
    if (clip < skin.clips.Size()) {
        const Assets::AnimationClip& animation = skin.clips[clip];
        for (uint32_t c = animation.channelOffset; c < animation.channelOffset + animation.channelCount; ++c) {
            const Assets::AnimationChannel& channel = skin.channels[c];
            if (channel.node < nodes.Size()) { SampleChannel(skin, channel, time, poses[channel.node]); }
        }
    }
    for (size_t i = 0; i < nodes.Size(); ++i) {
        if (nodes[i].parent < i) { poses[i] = Compose(poses[nodes[i].parent], poses[i]); }
    }

    DeformJoint palette[Assets::MAX_SKIN_JOINTS];
    AABB joints{};
    for (uint32_t j = 0; j < jointCount; ++j) {
        const Assets::SkinJoint& joint = skin.joints[j];
        const PoseTransform& world = joint.node < nodes.Size() ? poses[joint.node] : PoseTransform{};
        const PoseTransform skinned = Compose(world, {joint.inverseBind.rotation, joint.inverseBind.translation, joint.inverseBind.scale});
        palette[j] = DeformJoint{.position = Vec4(skinned.translation, skinned.scale), .rotation = Vec4(skinned.rotation.x, skinned.rotation.y, skinned.rotation.z, skinned.rotation.w)};
        joints.min = glm::min(joints.min, world.translation);
        joints.max = glm::max(joints.max, world.translation);
    }
    const Vec3 pad(0.25f * glm::length(model.bounds.aabb.max - model.bounds.aabb.min));
    run.poseBox = {joints.min - pad, joints.max + pad};

    DeformStore& store = registry.ServiceMut<DeformStore>();
    const uint32_t poseOffset = store.SubmitPalette(Core::Span<const DeformJoint>(palette, jointCount));
    if (poseOffset == DeformStore::INVALID_POSE) { return; }
    for (const uint32_t slot : run.deformSlots) { store.SubmitPose(slot, poseOffset, jointCount, bStill); }
    run.posedClip = clip;
    run.posedTime = time;
    run.bPosed = true;
}

static void UpdateBounds(SystemRegistry& registry, const Component::SkinnedMeshRuntime& run)
{
    const AABB box = run.poseBox.Transformed(run.modelMatrix);
    const Vec4 sphere(box.Center(), glm::length(box.HalfExtents()));
    DeformStore& store = registry.ServiceMut<DeformStore>();
    for (const uint32_t slot : run.deformSlots) { store.SetBounds(slot, sphere, box.min, box.max); }
    for (uint32_t i = 0; i < run.instances.count; ++i) {
        registry.ServiceMut<InstanceWorldBounds>().Set(run.instances.offset + i, sphere, registry.ServiceMut<InstanceBoundsChanges>());
    }
}

static void PlaceModel(SystemRegistry& registry, Component::SkinnedMeshRuntime& run, const Mat4& world)
{
    ModelStore& models = registry.ServiceMut<ModelStore>();
    const Model row{world, run.modelMatrix};
    if (!models.SetModel(run.modelRange.offset, row)) {
        models.MakeDynamic(run.modelRange);
        registry.ServiceMut<InstanceDirty>().MarkRange(run.instances.offset, run.instances.count);
        models.SetModel(run.modelRange.offset, row);
    }
    run.bSettling = world != run.modelMatrix;
    run.modelMatrix = world;
}

/**
 * Advances the entity's clip while the scene runs. @return the clip to pose, ~0u for the exported pose
 */
static uint32_t TickAnimator(EngineState* state, SystemRegistry& registry, entt::entity entity, Component::SkinnedMeshRuntime& run, const Assets::SkinData& skin, float& outTime)
{
    outTime = 0.0f;
    const auto* animator = registry.TryGet<Component::AnimatorComponent>(entity);
    if (!animator || !IsRunning(state) || skin.clips.Size() == 0) { return ~0u; }
    if (!registry.Has<Component::AnimatorRuntime>(entity)) {
        if (!animator->bPlayOnStart) { return ~0u; }
        registry.Add<Component::AnimatorRuntime>(entity, Component::AnimatorRuntime{.time = animator->startTime});
    }
    uint32_t clip = FindClip(skin, animator->clip);
    if (clip == ~0u) {
        if (!run.bClipWarned && !animator->clip.IsEmpty()) { LOG_WARN(Engine, "Animator clip '{}' not found; playing '{}'", animator->clip.c_str(), skin.clips[0].name); }
        run.bClipWarned = true;
        clip = 0;
    }

    auto& anim = registry.GetMut<Component::AnimatorRuntime>(entity);
    const float duration = skin.clips[clip].duration;
    if (!anim.bFinished && !animator->bPaused) {
        const auto* timeScale = registry.TryGet<Component::TimeScaleRuntime>(entity);
        anim.time += state->timeFrame->deltaTime * animator->speed * (timeScale ? timeScale->scale : 1.0f);
        if (animator->bLoop && duration > 0.0f) {
            anim.time = std::fmod(anim.time, duration);
            if (anim.time < 0.0f) { anim.time += duration; }
        }
        else if (anim.time >= duration || anim.time < 0.0f) {
            anim.time = glm::clamp(anim.time, 0.0f, duration);
            anim.bFinished = true;
        }
    }
    outTime = anim.time;
    return clip;
}

static bool NeedsPose(const SystemRegistry& registry, const Component::SkinnedMeshRuntime& run)
{
    const DeformStore& store = registry.Service<DeformStore>();
    for (const uint32_t slot : run.deformSlots) {
        if (store.NeedsPose(slot)) { return true; }
    }
    return false;
}

void UpdateSkinnedMeshes(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    ZoneScoped;
    auto meshes = registry.View<Component::SkinnedMeshComponent>();
    if (meshes.size() == 0) { return; }
    auto entities = Core::ArenaFixedVector<entt::entity>(&ctx->gameplayArena.Get(), meshes.size());
    for (const entt::entity entity : meshes) { entities.PushBack(entity); }

    for (const entt::entity entity : entities) {
        if (!registry.Has<Component::SkinnedMeshRuntime>(entity)) { registry.Add<Component::SkinnedMeshRuntime>(entity, Component::SkinnedMeshRuntime{}); }
        const auto& mesh = registry.Get<Component::SkinnedMeshComponent>(entity);
        auto& run = registry.GetMut<Component::SkinnedMeshRuntime>(entity);
        if (run.modelId != mesh.modelId) {
            Release(registry, run);
            run.modelId = mesh.modelId;
            run.bFailed = false;
        }
        if (!run.modelId.IsValid() || run.bFailed) { continue; }
        if (!run.model.IsValid()) {
            run.model = registry.Assets().LoadSkinnedModel(run.modelId);
            if (!run.model.IsValid()) { continue; }
        }
        const Assets::SkinnedModel* model = registry.Assets().GetSkinnedModel(run.model);
        if (!model || model->modelLoadState == Assets::SkinnedModel::ModelLoadState::NotLoaded) { continue; }
        if (run.instances.IsValid() && !SameOverrides({run.materialOverrides.Data(), run.materialOverrides.Size()}, {mesh.materialOverrides.Data(), mesh.materialOverrides.Size()})) {
            ReleaseDraw(registry, run);
        }
        const Mat4 world = Component::ComputeWorldTransform(registry, entity).GetMatrix();
        const bool bCreated = !run.instances.IsValid();
        if (model->modelLoadState == Assets::SkinnedModel::ModelLoadState::FailedToLoad || (bCreated && !CreateInstances(registry, entity, mesh, run, *model, world))) {
            Release(registry, run);
            run.bFailed = true;
            continue;
        }

        bool bBoundsDirty = false;
        if (bCreated || run.bSettling || world != run.modelMatrix) {
            PlaceModel(registry, run, world);
            bBoundsDirty = true;
        }
        float time = 0.0f;
        const uint32_t clip = TickAnimator(state, registry, entity, run, model->skin, time);
        const bool bChanged = !run.bPosed || clip != run.posedClip || time != run.posedTime;
        if (bChanged || NeedsPose(registry, run)) {
            PushPose(ctx, registry, run, *model, clip, time, !bChanged);
            bBoundsDirty = true;
        }
        if (bBoundsDirty) { UpdateBounds(registry, run); }
    }
}
} // Engine
