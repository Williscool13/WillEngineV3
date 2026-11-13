//
// Created by William on 2026-11-12.
//

#include "engine/resources/model/deform_store.h"

#include "utils/logging/log.h"
#include "render/interface/render_interface.h"

namespace Engine
{
void DeformStore::Init(uint32_t slotCapacity, uint32_t vertexCapacity, Core::TlsfAllocator* alloc, Core::AllocTag tag)
{
    slots_.Init(slotCapacity, alloc, tag, "DeformStore");
    vertices_.Init(vertexCapacity, alloc, tag, "DeformStoreVertices");
    rows_ = Core::HeapArray<DeformedGeometry>(alloc, tag, slotCapacity);
    infos_ = Core::HeapArray<SlotInfo>(alloc, tag, slotCapacity);
    dirty_.Init(slotCapacity, Render::FRAME_BUFFER_COUNT, alloc, tag);
    pendingFrees_ = Core::Vector<PendingFree>(alloc, tag);
    poses_ = Core::Vector<DeformJoint>(alloc, tag);
    jobs_ = Core::Vector<DeformJob>(alloc, tag);
    jobSlots_ = Core::Vector<uint32_t>(alloc, tag);
    movedLastFrame_ = Core::Vector<uint32_t>(alloc, tag);
}

uint32_t DeformStore::Allocate(uint32_t vertexCount, uint32_t templateVertexBase, const Vec3& templateBoundsMin, const Vec3& templateBoundsMax)
{
    if (vertexCount == 0) { return INVALID_SLOT; }
    const Core::RangeAllocator::Range vertices = vertices_.Allocate(vertexCount * DEFORM_VERTEX_VERSIONS);
    if (!vertices.IsValid()) {
        LOG_ERROR(Engine, "Deform vertex pool full; cannot allocate {} vertices x {} versions", vertexCount, DEFORM_VERTEX_VERSIONS);
        return INVALID_SLOT;
    }
    const Core::RangeAllocator::Range slot = slots_.Allocate(1);
    if (!slot.IsValid()) {
        vertices_.Free(vertices);
        LOG_ERROR(Engine, "Deform store full ({} slots)", slots_.GetCapacity());
        return INVALID_SLOT;
    }

    infos_[slot.offset] = {.vertices = vertices,
                           .vertexCount = vertexCount,
                           .templateVertexBase = templateVertexBase,
                           .version = 0,
                           .templateBoundsMin = templateBoundsMin,
                           .templateBoundsMax = templateBoundsMax};
    const int32_t delta = Delta(infos_[slot.offset], 0);
    Write(slot.offset, DeformedGeometry{.vertexDelta = delta, .prevVertexDelta = delta});
    return slot.offset;
}

void DeformStore::Free(uint32_t& slot)
{
    if (slot == INVALID_SLOT) { return; }
    if (infos_[slot].job != INVALID_JOB) { jobs_[infos_[slot].job].vertexCount = 0; }
    Write(slot, DeformedGeometry{});
    pendingFrees_.PushBack({.slot = slot, .vertices = infos_[slot].vertices, .frame = frame_});
    infos_[slot] = {};
    slot = INVALID_SLOT;
}

void DeformStore::Tick(uint64_t frame)
{
    frame_ = frame;
    while (!pendingFrees_.IsEmpty() && frame_ - pendingFrees_[0].frame >= REUSE_DELAY_FRAMES) {
        slots_.Free({pendingFrees_[0].slot, 1});
        vertices_.Free(pendingFrees_[0].vertices);
        pendingFrees_.RemoveAt(0);
    }
    for (const uint32_t slot : movedLastFrame_) {
        if (infos_[slot].job == INVALID_JOB) { Settle(slot); }
    }
}

uint32_t DeformStore::Advance(uint32_t slot)
{
    SlotInfo& info = infos_[slot];
    info.version = (info.version + 1) % DEFORM_VERTEX_VERSIONS;
    DeformedGeometry row = rows_[slot];
    row.vertexDelta = Delta(info, info.version);
    row.prevVertexDelta = info.bPosed ? rows_[slot].vertexDelta : row.vertexDelta;
    info.bPosed = true;
    Write(slot, row);
    return info.vertices.offset + info.version * info.vertexCount;
}

void DeformStore::Settle(uint32_t slot)
{
    DeformedGeometry row = rows_[slot];
    if (row.prevVertexDelta == row.vertexDelta) { return; }
    row.prevVertexDelta = row.vertexDelta;
    Write(slot, row);
}

void DeformStore::SetBounds(uint32_t slot, const Vec4& sphere, const Vec3& boxMin, const Vec3& boxMax)
{
    DeformedGeometry row = rows_[slot];
    row.boundingSphere = sphere;
    row.boundingBoxMin = boxMin;
    row.boundingBoxMax = boxMax;
    Write(slot, row);
}

void DeformStore::SubmitPose(uint32_t slot, Core::Span<const DeformJoint> joints, float radius)
{
    SlotInfo& info = infos_[slot];
    if (info.job != INVALID_JOB) {
        const DeformJob& job = jobs_[info.job];
        if (job.jointCount != joints.Size()) { return; }
        for (size_t i = 0; i < joints.Size(); ++i) { poses_[job.poseOffset + i] = joints[i]; }
        jobs_[info.job].radius = radius;
        return;
    }
    if (joints.Size() < 2) { return; }
    if (poses_.Size() + joints.Size() > MAX_DEFORM_POSE_JOINTS) {
        if (!bPoseOverflowLogged_) { LOG_WARN(Engine, "Deform poses full ({} joints); dropping poses until the next render frame", MAX_DEFORM_POSE_JOINTS); }
        bPoseOverflowLogged_ = true;
        return;
    }
    const auto poseOffset = static_cast<uint32_t>(poses_.Size());
    for (const DeformJoint& joint : joints) { poses_.PushBack(joint); }
    const Vec3 extent = info.templateBoundsMax - info.templateBoundsMin;
    info.job = static_cast<uint32_t>(jobs_.Size());
    jobs_.PushBack(DeformJob{
        .poseOffset = poseOffset,
        .jointCount = static_cast<uint32_t>(joints.Size()),
        .templateVertexBase = info.templateVertexBase,
        .vertexCount = info.vertexCount,
        .outputOffset = Advance(slot),
        .radius = radius,
        .templateBoundsMin = Vec4(info.templateBoundsMin, 0.0f),
        .templateBoundsExtent = Vec4(extent, 0.0f),
    });
    jobSlots_.PushBack(slot);
}

void DeformStore::ClearJobs()
{
    movedLastFrame_.Clear();
    for (const uint32_t slot : jobSlots_) {
        if (infos_[slot].job == INVALID_JOB) { continue; }
        infos_[slot].job = INVALID_JOB;
        movedLastFrame_.PushBack(slot);
    }
    jobSlots_.Clear();
    jobs_.Clear();
    poses_.Clear();
    bPoseOverflowLogged_ = false;
}
} // Engine
