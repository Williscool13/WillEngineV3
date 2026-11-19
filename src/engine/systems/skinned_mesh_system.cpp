//
// Created by William on 2026-11-19.
//

#include "skinned_mesh_system.h"

#include <tracy/Tracy.hpp>

#include "assets/resources/model/skinned_model.h"
#include "core/containers/arena_fixed_vector.h"
#include "engine/asset_loader.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/core_components.h"
#include "engine/components/render/skinned_mesh_component.h"
#include "engine/material_manager.h"
#include "engine/resources/light/tri_light_store.h"
#include "engine/resources/model/deform_store.h"
#include "engine/resources/model/instance_store.h"
#include "engine/resources/model/model_store.h"
#include "engine/systems/render_systems_helpers.h"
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

static void PushBindPose(SystemRegistry& registry, Component::SkinnedMeshRuntime& run, const Assets::SkinnedModel& model, bool bStill)
{
    const uint32_t jointCount = static_cast<uint32_t>(model.skin.joints.Size());
    if (jointCount == 0 || jointCount > Assets::MAX_SKIN_JOINTS) { return; }
    DeformJoint palette[Assets::MAX_SKIN_JOINTS];
    for (uint32_t i = 0; i < jointCount; ++i) { palette[i] = DeformJoint{.position = Vec4(0.0f, 0.0f, 0.0f, 1.0f), .rotation = Vec4(0.0f, 0.0f, 0.0f, 1.0f)}; }

    DeformStore& store = registry.ServiceMut<DeformStore>();
    const uint32_t poseOffset = store.SubmitPalette(Core::Span<const DeformJoint>(palette, jointCount));
    if (poseOffset == DeformStore::INVALID_POSE) { return; }
    for (const uint32_t slot : run.deformSlots) { store.SubmitPose(slot, poseOffset, jointCount, bStill); }
    run.bPosed = true;
}

static void PlaceModel(SystemRegistry& registry, Component::SkinnedMeshRuntime& run, const Assets::SkinnedModel& model, const Mat4& world)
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

    const AABB box = model.bounds.aabb.Transformed(world);
    const Vec4 sphere(box.Center(), glm::length(box.HalfExtents()));
    DeformStore& store = registry.ServiceMut<DeformStore>();
    for (const uint32_t slot : run.deformSlots) { store.SetBounds(slot, sphere, box.min, box.max); }
    for (uint32_t i = 0; i < run.instances.count; ++i) {
        registry.ServiceMut<InstanceWorldBounds>().Set(run.instances.offset + i, sphere, registry.ServiceMut<InstanceBoundsChanges>());
    }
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

        if (bCreated || run.bSettling || world != run.modelMatrix) { PlaceModel(registry, run, *model, world); }
        if (!run.bPosed || NeedsPose(registry, run)) { PushBindPose(registry, run, *model, run.bPosed); }
    }
}
} // Engine
