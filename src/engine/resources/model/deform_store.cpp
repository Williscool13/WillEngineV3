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
}

uint32_t DeformStore::Allocate(uint32_t vertexCount, uint32_t templateVertexBase)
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

    infos_[slot.offset] = {.vertices = vertices, .vertexCount = vertexCount, .templateVertexBase = templateVertexBase, .version = 0};
    const int32_t delta = Delta(infos_[slot.offset], 0);
    Write(slot.offset, DeformedGeometry{.vertexDelta = delta, .prevVertexDelta = delta});
    return slot.offset;
}

void DeformStore::Free(uint32_t& slot)
{
    if (slot == INVALID_SLOT) { return; }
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
}

uint32_t DeformStore::Advance(uint32_t slot)
{
    SlotInfo& info = infos_[slot];
    info.version = (info.version + 1) % DEFORM_VERTEX_VERSIONS;
    DeformedGeometry row = rows_[slot];
    row.prevVertexDelta = row.vertexDelta;
    row.vertexDelta = Delta(info, info.version);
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

uint32_t DeformStore::PushPose(Core::Span<const DeformJoint> joints)
{
    if (poses_.Size() + joints.Size() > MAX_DEFORM_POSE_JOINTS) {
        if (!bPoseOverflowLogged_) { LOG_WARN(Engine, "Deform poses full ({} joints); dropping poses until the next render frame", MAX_DEFORM_POSE_JOINTS); }
        bPoseOverflowLogged_ = true;
        return INVALID_POSE;
    }
    const auto offset = static_cast<uint32_t>(poses_.Size());
    for (const DeformJoint& joint : joints) { poses_.PushBack(joint); }
    return offset;
}
} // Engine
