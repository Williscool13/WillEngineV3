//
// Created by William on 2026-11-12.
//

#include "engine/resources/model/deform_store.h"

#include "assets/resources/model/model_types.h"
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
    blasBuilds_ = Core::Vector<DeformBlasBuild>(alloc, tag);
    jobSlots_ = Core::Vector<uint32_t>(alloc, tag);
    movedLastFrame_ = Core::Vector<uint32_t>(alloc, tag);
    lastJobSlots_ = Core::Vector<uint32_t>(alloc, tag);
}

static constexpr float LOD_HYSTERESIS = 1.25f;
static constexpr float LOD_ERROR_PIXELS = 1.0f;
static constexpr float LOD_MIN_DISTANCE = 0.01f;

static float PolylineDistance(const Vec3* points, uint32_t count, const Vec3& p)
{
    float best = glm::length(points[0] - p);
    for (uint32_t i = 1; i < count; ++i) {
        const Vec3 segment = points[i] - points[i - 1];
        const float lengthSq = glm::dot(segment, segment);
        const float t = lengthSq > 0.0f ? glm::clamp(glm::dot(p - points[i - 1], segment) / lengthSq, 0.0f, 1.0f) : 0.0f;
        best = glm::min(best, glm::length(points[i - 1] + t * segment - p));
    }
    return best;
}

static uint32_t CoarsestUnder(const float (&errors)[LOD_COUNT], float pixelsPerUnit, float pixels)
{
    uint32_t lod = 0;
    while (lod + 1 < LOD_COUNT && errors[lod + 1] * pixelsPerUnit <= pixels) { ++lod; }
    return lod;
}

static uint32_t SelectLod(float screenSize, int32_t lodBias)
{
    uint32_t lod = 0;
    if (screenSize < LOD_SCREEN_SIZE_3) { lod = 3; }
    else if (screenSize < LOD_SCREEN_SIZE_2) { lod = 2; }
    else if (screenSize < LOD_SCREEN_SIZE_1) { lod = 1; }
    return glm::min(lod + static_cast<uint32_t>(glm::max(lodBias, 0)), LOD_COUNT - 1);
}

uint32_t DeformStore::Allocate(const uint32_t (&lodVertexCounts)[LOD_COUNT], const Assets::PrimitiveLodIndices* localLodIndices, uint32_t templateVertexBase, const Vec3& templateBoundsMin,
                               const Vec3& templateBoundsMax)
{
    if (lodVertexCounts[0] == 0) { return INVALID_SLOT; }
    const Core::RangeAllocator::Range slot = slots_.Allocate(1);
    if (!slot.IsValid()) {
        LOG_ERROR(Engine, "Deform store full ({} slots)", slots_.GetCapacity());
        return INVALID_SLOT;
    }
    SlotInfo& info = infos_[slot.offset];
    info = {.templateVertexBase = templateVertexBase, .templateBoundsMin = templateBoundsMin, .templateBoundsMax = templateBoundsMax};
    for (uint32_t l = 0; l < LOD_COUNT; ++l) {
        info.lodVertexCounts[l] = lodVertexCounts[l];
        info.lodIndexOffsets[l] = localLodIndices ? localLodIndices->indexOffset[l] : 0;
        info.lodTriangleCounts[l] = localLodIndices ? localLodIndices->triangleCount[l] : 0;
    }
    Write(slot.offset, DeformedGeometry{});
    return slot.offset;
}

void DeformStore::SetSkin(uint32_t slot, uint32_t skinOffset, uint32_t influences)
{
    SlotInfo& info = infos_[slot];
    info.deformer = DEFORMER_SKIN;
    info.skinOffset = skinOffset;
    info.skinInfluences = influences;
}

void DeformStore::Free(uint32_t& slot)
{
    if (slot == INVALID_SLOT) { return; }
    if (infos_[slot].job != INVALID_JOB) { jobs_[infos_[slot].job].vertexCount = 0; }
    if (infos_[slot].bBlas) { blasBuilds_.PushBack(DeformBlasBuild{.slot = slot}); }
    Write(slot, DeformedGeometry{});
    pendingFrees_.PushBack({.slot = slot, .vertices = infos_[slot].vertices, .frame = frame_});
    infos_[slot] = {};
    slot = INVALID_SLOT;
}

void DeformStore::Tick(uint64_t frame)
{
    frame_ = frame;
    while (!pendingFrees_.IsEmpty() && frame_ - pendingFrees_[0].frame >= REUSE_DELAY_FRAMES) {
        if (pendingFrees_[0].slot != INVALID_SLOT) { slots_.Free({pendingFrees_[0].slot, 1}); }
        vertices_.Free(pendingFrees_[0].vertices);
        pendingFrees_.RemoveAt(0);
    }
    for (const uint32_t slot : movedLastFrame_) {
        if (infos_[slot].job == INVALID_JOB) { Settle(slot); }
    }
    frameStats_.multiVersionSlots = 0;
    for (uint32_t slot = 0; slot < GetWatermark(); ++slot) {
        const SlotInfo& info = infos_[slot];
        if (info.bPosed && info.versions > 1) { ++frameStats_.multiVersionSlots; }
        if (!info.bPosed || info.job != INVALID_JOB || frame_ - info.lastWriteFrame < DORMANT_FRAMES) { continue; }
        if (info.versions > 1 || info.stride > info.lodVertexCounts[rows_[slot].lod]) { Shrink(slot); }
    }
}

void DeformStore::Shrink(uint32_t slot)
{
    SlotInfo& info = infos_[slot];
    const uint32_t current = info.vertices.offset + info.version * info.stride;
    const uint32_t keep = info.lodVertexCounts[rows_[slot].lod];
    const uint32_t end = info.vertices.offset + info.vertices.count;
    if (current > info.vertices.offset) { pendingFrees_.PushBack({.vertices = {info.vertices.offset, current - info.vertices.offset}, .frame = frame_}); }
    if (current + keep < end) { pendingFrees_.PushBack({.vertices = {current + keep, end - current - keep}, .frame = frame_}); }
    info.vertices = {current, keep};
    info.stride = keep;
    info.versions = 1;
    info.version = 0;
    info.writtenLod = rows_[slot].lod;
}

bool DeformStore::Reallocate(uint32_t slot, uint32_t versions, uint32_t lod)
{
    SlotInfo& info = infos_[slot];
    const uint32_t stride = info.lodVertexCounts[lod];
    const Core::RangeAllocator::Range vertices = vertices_.Allocate(stride * versions);
    if (!vertices.IsValid()) {
        LOG_ERROR(Engine, "Deform vertex pool full; cannot allocate {} vertices x {} versions", stride, versions);
        return false;
    }
    if (info.vertices.IsValid()) { pendingFrees_.PushBack({.vertices = info.vertices, .frame = frame_}); }
    info.vertices = vertices;
    info.stride = stride;
    info.versions = versions;
    info.version = versions - 1;
    return true;
}

void DeformStore::SetLod(uint32_t slot, uint32_t lod)
{
    DeformedGeometry row = rows_[slot];
    row.lod = lod;
    Write(slot, row);
    infos_[slot].lastWriteFrame = frame_;
}

uint32_t DeformStore::Advance(uint32_t slot)
{
    SlotInfo& info = infos_[slot];
    info.version = (info.version + 1) % info.versions;
    DeformedGeometry row = rows_[slot];
    row.vertexDelta = Delta(info, info.version);
    row.prevVertexDelta = info.bPosed ? rows_[slot].vertexDelta : row.vertexDelta;
    info.bPosed = true;
    info.lastWriteFrame = frame_;
    Write(slot, row);
    return info.vertices.offset + info.version * info.stride;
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

void DeformStore::SetLodShape(uint32_t slot, const float (&errors)[LOD_COUNT], Core::Span<const Vec3> points)
{
    SlotInfo& info = infos_[slot];
    for (uint32_t l = 0; l < LOD_COUNT; ++l) { info.lodErrors[l] = errors[l]; }
    info.lodPointCount = static_cast<uint32_t>(glm::min(points.Size(), static_cast<size_t>(MAX_LOD_POINTS)));
    for (uint32_t i = 0; i < info.lodPointCount; ++i) { info.lodPoints[i] = points[i]; }
}

uint32_t DeformStore::PickLod(uint32_t slot) const
{
    const SlotInfo& info = infos_[slot];
    if (!bHasCamera_) { return LOD_COUNT - 1; }
    if (info.lodPointCount > 0) {
        const float pixelsPerUnit = lodScreenSizeScale_ / glm::max(PolylineDistance(info.lodPoints, info.lodPointCount, cameraPos_), LOD_MIN_DISTANCE);
        const auto biased = [this](uint32_t lod) { return glm::min(lod + static_cast<uint32_t>(glm::max(lodBias_, 0)), LOD_COUNT - 1); };
        return glm::clamp(info.pickedLod, biased(CoarsestUnder(info.lodErrors, pixelsPerUnit, LOD_ERROR_PIXELS / LOD_HYSTERESIS)),
                          biased(CoarsestUnder(info.lodErrors, pixelsPerUnit, LOD_ERROR_PIXELS)));
    }
    const Vec4& sphere = rows_[slot].boundingSphere;
    const float screenSize = sphere.w / glm::max(glm::length(Vec3(sphere) - cameraPos_), sphere.w) * lodScreenSizeScale_;
    return glm::clamp(info.pickedLod, SelectLod(screenSize * LOD_HYSTERESIS, lodBias_), SelectLod(screenSize, lodBias_));
}

void DeformStore::PickLods(const Vec3& cameraPos, float lodScreenSizeScale, int32_t lodBias)
{
    bHasCamera_ = true;
    cameraPos_ = cameraPos;
    lodScreenSizeScale_ = lodScreenSizeScale;
    lodBias_ = lodBias;
    for (uint32_t slot = 0; slot < GetWatermark(); ++slot) {
        SlotInfo& info = infos_[slot];
        if (!IsLive(slot) || !info.bPosed) { continue; }
        info.pickedLod = PickLod(slot);
        if (info.pickedLod > rows_[slot].lod) { SetLod(slot, info.pickedLod); }
    }
}

void DeformStore::SubmitPose(uint32_t slot, Core::Span<const DeformJoint> joints, float radius, bool bStill)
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
    const uint32_t poseOffset = SubmitPalette(joints);
    if (poseOffset == INVALID_POSE) { return; }
    SubmitJob(slot, poseOffset, static_cast<uint32_t>(joints.Size()), radius, bStill);
}

uint32_t DeformStore::SubmitPalette(Core::Span<const DeformJoint> joints)
{
    if (poses_.Size() + joints.Size() > MAX_DEFORM_POSE_JOINTS) {
        if (!bPoseOverflowLogged_) { LOG_WARN(Engine, "Deform poses full ({} joints); dropping poses until the next render frame", MAX_DEFORM_POSE_JOINTS); }
        bPoseOverflowLogged_ = true;
        return INVALID_POSE;
    }
    const auto poseOffset = static_cast<uint32_t>(poses_.Size());
    for (const DeformJoint& joint : joints) { poses_.PushBack(joint); }
    return poseOffset;
}

void DeformStore::SubmitPose(uint32_t slot, uint32_t poseOffset, uint32_t jointCount, bool bStill)
{
    SlotInfo& info = infos_[slot];
    if (info.job != INVALID_JOB) {
        if (jobs_[info.job].jointCount == jointCount) { jobs_[info.job].poseOffset = poseOffset; }
        return;
    }
    if (poseOffset == INVALID_POSE || jointCount == 0) { return; }
    SubmitJob(slot, poseOffset, jointCount, 0.0f, bStill);
}

void DeformStore::SubmitJob(uint32_t slot, uint32_t poseOffset, uint32_t jointCount, float radius, bool bStill)
{
    SlotInfo& info = infos_[slot];
    const bool bFirst = !info.bPosed;
    if (bFirst) {
        info.pickedLod = PickLod(slot);
        DeformedGeometry row = rows_[slot];
        row.lod = info.pickedLod;
        Write(slot, row);
    }
    const bool bRefresh = !bFirst && bStill && info.versions == 1;
    const uint32_t jobLod = bRefresh ? info.pickedLod : glm::min(info.pickedLod, rows_[slot].lod);
    const uint32_t versions = bFirst || bRefresh ? 1u : DEFORM_VERTEX_VERSIONS;
    if ((bRefresh || info.versions != versions || info.stride < info.lodVertexCounts[jobLod]) && !Reallocate(slot, versions, jobLod)) { return; }

    const Vec3 extent = info.templateBoundsMax - info.templateBoundsMin;
    const uint32_t previousLod = info.writtenLod;
    info.job = static_cast<uint32_t>(jobs_.Size());
    jobs_.PushBack(DeformJob{
        .poseOffset = poseOffset,
        .jointCount = jointCount,
        .templateVertexBase = info.templateVertexBase,
        .vertexCount = info.lodVertexCounts[jobLod],
        .outputOffset = Advance(slot),
        .radius = radius,
        .deformer = info.deformer,
        .skinOffset = info.skinOffset,
        .skinInfluences = info.skinInfluences,
        .templateBoundsMin = Vec4(info.templateBoundsMin, 0.0f),
        .templateBoundsExtent = Vec4(extent, 0.0f),
    });
    jobSlots_.PushBack(slot);
    info.writtenLod = jobLod;
    if (bRefresh) {
        DeformedGeometry row = rows_[slot];
        row.prevVertexDelta = row.vertexDelta;
        row.lod = jobLod;
        Write(slot, row);
        return;
    }
    if (rows_[slot].lod != info.pickedLod && previousLod <= info.pickedLod) { SetLod(slot, info.pickedLod); }
}

void DeformStore::CollectBlasBuilds()
{
    for (uint32_t slot = 0; slot < GetWatermark(); ++slot) {
        SlotInfo& info = infos_[slot];
        if (!IsLive(slot) || !info.bPosed) { continue; }
        const DeformedGeometry& row = rows_[slot];
        const uint32_t lod = row.lod;
        if (info.lodTriangleCounts[lod] == 0) { continue; }
        if (info.bBlas && info.blasDelta == row.vertexDelta && info.blasLod == lod) { continue; }
        blasBuilds_.PushBack(DeformBlasBuild{
            .slot = slot,
            .vertexOffset = info.templateVertexBase + static_cast<uint32_t>(row.vertexDelta),
            .vertexCount = info.lodVertexCounts[lod],
            .indexOffset = info.lodIndexOffsets[lod],
            .triangleCount = info.lodTriangleCounts[lod],
        });
        info.bBlas = true;
        info.blasDelta = row.vertexDelta;
        info.blasLod = lod;
    }
}

void DeformStore::ClearJobs()
{
    blasBuilds_.Clear();
    frameStats_.jobs = static_cast<uint32_t>(jobs_.Size());
    frameStats_.poseJoints = static_cast<uint32_t>(poses_.Size());
    movedLastFrame_.Clear();
    lastJobSlots_.Clear();
    for (const uint32_t slot : jobSlots_) {
        lastJobSlots_.PushBack(slot);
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
