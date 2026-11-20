//
// Created by William on 2026-11-12.
//

#ifndef WILL_ENGINE_DEFORM_STORE_H
#define WILL_ENGINE_DEFORM_STORE_H

#include <cstdint>

#include "core/containers/heap_array.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/memory/dirty_bits.h"
#include "core/memory/range_allocator.h"
#include "core/types/math.h"
#include "render/shaders/model_interop.h"

namespace Assets
{
struct PrimitiveLodIndices;
}

namespace Engine
{
/**
 * Holds the current shape of meshes whose vertices move every frame, such as ropes, so the renderer draws them in that shape instead of their original model.
 * Not thread-safe.
 */
class DeformStore
{
public:
    static constexpr const char* COMPONENT_NAME = "DeformStore";

    static constexpr uint32_t INVALID_SLOT = ~0u;
    static constexpr uint32_t INVALID_POSE = ~0u;
    static constexpr uint32_t REUSE_DELAY_FRAMES = DEFORM_VERTEX_VERSIONS;
    static constexpr uint32_t DORMANT_FRAMES = 60;
    static constexpr uint32_t MAX_LOD_POINTS = 16;

    void Init(uint32_t slotCapacity, uint32_t vertexCapacity, Core::TlsfAllocator* alloc, Core::AllocTag tag = Core::AllocTag::RenderMesh);

    /**
     * lodVertexCounts[l]: vertices LOD l and every coarser LOD use, a prefix of the template.
     */
    uint32_t Allocate(const uint32_t (&lodVertexCounts)[LOD_COUNT], const Assets::PrimitiveLodIndices* localLodIndices, uint32_t templateVertexBase, const Vec3& templateBoundsMin,
                      const Vec3& templateBoundsMax);

    void SetSkin(uint32_t slot, uint32_t skinOffset, uint32_t influences);

    void Free(uint32_t& slot);

    /** Once per render frame before the payload is read: frees quarantined slots and settles slots that moved last frame but got no pose since. */
    void Tick(uint64_t frame);

    /**
     * The slot's pose for the next render frame; a later call before ClearJobs replaces it. jointCount must stay the same for a slot.
     * @param bStill the pose equals the last one and only the picked LOD needs deforming; a dormant slot then stays at one version.
     */
    void SubmitPose(uint32_t slot, Core::Span<const DeformJoint> joints, float radius, bool bStill = false);

    /**
     * Joints several slots' poses can share for the next render frame.
     * @return INVALID_POSE when the pose buffer is full
     */
    uint32_t SubmitPalette(Core::Span<const DeformJoint> joints);

    /** As SubmitPose, reading a palette from SubmitPalette. */
    void SubmitPose(uint32_t slot, uint32_t poseOffset, uint32_t jointCount, bool bStill = false);

    void SetBounds(uint32_t slot, const Vec4& sphere, const Vec3& boxMin, const Vec3& boxMax);

    /**
     * What the LOD pick measures, kept until the next call: each LOD band's world-space error against the true surface, and a polyline through the shape for the
     * nearest distance. Without it the pick falls back to the bounding sphere's screen size.
     */
    void SetLodShape(uint32_t slot, const float (&errors)[LOD_COUNT], Core::Span<const Vec3> points);

    /** Once per render frame before the payload is read: each posed slot's coarsest LOD whose error stays under a pixel at the shape's nearest point. A coarser LOD applies at once, a finer one once a pose has deformed it. */
    void PickLods(const Vec3& cameraPos, float lodScreenSizeScale, int32_t lodBias);

    /** The slot's picked LOD is not drawn yet and waits on a pose, even if the pose has not changed. */
    [[nodiscard]] bool NeedsPose(uint32_t slot) const { return infos_[slot].bPosed && rows_[slot].lod != infos_[slot].pickedLod; }

    [[nodiscard]] Core::Span<const DeformJoint> Poses() const { return {poses_.Data(), poses_.Size()}; }
    [[nodiscard]] Core::Span<const DeformJob> Jobs() const { return {jobs_.Data(), jobs_.Size()}; }

    /**
     * After PickLods and Tick.
     */
    void CollectBlasBuilds();

    [[nodiscard]] Core::Span<const DeformBlasBuild> BlasBuilds() const { return {blasBuilds_.Data(), blasBuilds_.Size()}; }

    /** After the jobs and poses are copied for the render frame. */
    void ClearJobs();

    [[nodiscard]] const DeformedGeometry& GetGeometry(uint32_t slot) const { return rows_[slot]; }
    [[nodiscard]] const DeformedGeometry* Geometries() const { return rows_.Data(); }

    template<typename Fn>
    void DrainDirty(uint32_t setIndex, Fn&& emit) { dirty_.Drain(setIndex, GetWatermark(), std::forward<Fn>(emit)); }

    [[nodiscard]] uint32_t GetWatermark() const { return slots_.GetWatermark(); }
    [[nodiscard]] Core::RangeAllocator::Stats GetStats() const { return slots_.GetStats(); }
    [[nodiscard]] Core::RangeAllocator::Stats GetVertexStats() const { return vertices_.GetStats(); }
    [[nodiscard]] uint32_t GetPendingFreeCount() const { return static_cast<uint32_t>(pendingFrees_.Size()); }
    [[nodiscard]] bool IsInitialized() const { return slots_.IsInitialized(); }

    /** The last render frame's: jobs and pose joints sent, and posed slots holding more than one vertex version. */
    struct FrameStats
    {
        uint32_t jobs{0};
        uint32_t poseJoints{0};
        uint32_t multiVersionSlots{0};
    };

    [[nodiscard]] const FrameStats& GetFrameStats() const { return frameStats_; }

    /** The slots the last render frame's jobs deformed. */
    [[nodiscard]] Core::Span<const uint32_t> LastJobSlots() const { return {lastJobSlots_.Data(), lastJobSlots_.Size()}; }

    struct SlotSummary
    {
        uint32_t deformer;
        uint32_t lod;
        uint32_t pickedLod;
        uint32_t versions;
    };

    [[nodiscard]] SlotSummary GetSlotSummary(uint32_t slot) const { return {infos_[slot].deformer, rows_[slot].lod, infos_[slot].pickedLod, infos_[slot].versions}; }

private:
    static constexpr uint32_t INVALID_JOB = ~0u;

    struct SlotInfo
    {
        Core::RangeAllocator::Range vertices{};
        uint32_t stride{0};
        uint32_t versions{0};
        uint32_t lodVertexCounts[LOD_COUNT]{};
        uint32_t lodIndexOffsets[LOD_COUNT]{};
        uint32_t lodTriangleCounts[LOD_COUNT]{};
        int32_t blasDelta{0};
        uint32_t blasLod{0};
        bool bBlas{false};
        uint32_t pickedLod{0};
        float lodErrors[LOD_COUNT]{};
        Vec3 lodPoints[MAX_LOD_POINTS]{};
        uint32_t lodPointCount{0};
        uint32_t writtenLod{0};
        uint32_t templateVertexBase{0};
        uint32_t version{0};
        uint32_t job{INVALID_JOB};
        uint64_t lastWriteFrame{0};
        Vec3 templateBoundsMin{0.0f};
        Vec3 templateBoundsMax{0.0f};
        uint32_t deformer{DEFORMER_ROPE};
        uint32_t skinOffset{0};
        uint32_t skinInfluences{0};
        bool bPosed{false};
    };

    struct PendingFree
    {
        uint32_t slot{INVALID_SLOT};
        Core::RangeAllocator::Range vertices{};
        uint64_t frame{0};
    };

    [[nodiscard]] int32_t Delta(const SlotInfo& info, uint32_t version) const
    {
        return static_cast<int32_t>(info.vertices.offset + version * info.stride - info.templateVertexBase);
    }

    [[nodiscard]] bool IsLive(uint32_t slot) const { return infos_[slot].lodVertexCounts[0] != 0; }

    [[nodiscard]] uint32_t PickLod(uint32_t slot) const;

    void SubmitJob(uint32_t slot, uint32_t poseOffset, uint32_t jointCount, float radius, bool bStill);

    bool Reallocate(uint32_t slot, uint32_t versions, uint32_t lod);

    void Shrink(uint32_t slot);

    void SetLod(uint32_t slot, uint32_t lod);

    uint32_t Advance(uint32_t slot);

    void Settle(uint32_t slot);

    void Write(uint32_t slot, const DeformedGeometry& row)
    {
        rows_[slot] = row;
        rows_[slot].indexOffset = infos_[slot].lodIndexOffsets[row.lod];
        rows_[slot].templateVertexBase = infos_[slot].templateVertexBase;
        dirty_.Mark(slot);
    }

    Core::RangeAllocator slots_{};
    Core::RangeAllocator vertices_{};
    Core::HeapArray<DeformedGeometry> rows_{};
    Core::HeapArray<SlotInfo> infos_{};
    Core::DirtyBits dirty_{};
    Core::Vector<PendingFree> pendingFrees_{};
    Core::Vector<DeformJoint> poses_{};
    Core::Vector<DeformJob> jobs_{};
    Core::Vector<DeformBlasBuild> blasBuilds_{};
    Core::Vector<uint32_t> jobSlots_{};
    Core::Vector<uint32_t> movedLastFrame_{};
    Core::Vector<uint32_t> lastJobSlots_{};
    FrameStats frameStats_{};
    bool bPoseOverflowLogged_{false};
    bool bHasCamera_{false};
    Vec3 cameraPos_{0.0f};
    float lodScreenSizeScale_{0.0f};
    int32_t lodBias_{0};
    uint64_t frame_{0};
};
} // Engine

#endif //WILL_ENGINE_DEFORM_STORE_H
