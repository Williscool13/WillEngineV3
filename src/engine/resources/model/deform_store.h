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
    static constexpr uint32_t REUSE_DELAY_FRAMES = DEFORM_VERTEX_VERSIONS;

    void Init(uint32_t slotCapacity, uint32_t vertexCapacity, Core::TlsfAllocator* alloc, Core::AllocTag tag = Core::AllocTag::RenderMesh);

    uint32_t Allocate(uint32_t vertexCount, uint32_t templateVertexBase, const Vec3& templateBoundsMin, const Vec3& templateBoundsMax);

    void Free(uint32_t& slot);

    /** Once per render frame before the payload is read: frees quarantined slots and settles slots that moved last frame but got no pose since. */
    void Tick(uint64_t frame);

    /** The slot's pose for the next render frame; a later call before ClearJobs replaces it. jointCount must stay the same for a slot. */
    void SubmitPose(uint32_t slot, Core::Span<const DeformJoint> joints, float radius);

    void SetBounds(uint32_t slot, const Vec4& sphere, const Vec3& boxMin, const Vec3& boxMax);

    [[nodiscard]] Core::Span<const DeformJoint> Poses() const { return {poses_.Data(), poses_.Size()}; }
    [[nodiscard]] Core::Span<const DeformJob> Jobs() const { return {jobs_.Data(), jobs_.Size()}; }

    /** After the jobs and poses are copied for the render frame. */
    void ClearJobs();

    [[nodiscard]] const DeformedGeometry& GetGeometry(uint32_t slot) const { return rows_[slot]; }
    [[nodiscard]] const DeformedGeometry* Geometries() const { return rows_.Data(); }

    template<typename Fn>
    void DrainDirty(uint32_t setIndex, Fn&& emit) { dirty_.Drain(setIndex, GetWatermark(), std::forward<Fn>(emit)); }

    [[nodiscard]] uint32_t GetWatermark() const { return slots_.GetWatermark(); }
    [[nodiscard]] Core::RangeAllocator::Stats GetStats() const { return slots_.GetStats(); }
    [[nodiscard]] Core::RangeAllocator::Stats GetVertexStats() const { return vertices_.GetStats(); }
    [[nodiscard]] bool IsInitialized() const { return slots_.IsInitialized(); }

private:
    static constexpr uint32_t INVALID_JOB = ~0u;

    struct SlotInfo
    {
        Core::RangeAllocator::Range vertices{};
        uint32_t vertexCount{0};
        uint32_t templateVertexBase{0};
        uint32_t version{0};
        uint32_t job{INVALID_JOB};
        Vec3 templateBoundsMin{0.0f};
        Vec3 templateBoundsMax{0.0f};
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
        return static_cast<int32_t>(info.vertices.offset + version * info.vertexCount - info.templateVertexBase);
    }

    uint32_t Advance(uint32_t slot);

    void Settle(uint32_t slot);

    void Write(uint32_t slot, const DeformedGeometry& row)
    {
        rows_[slot] = row;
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
    Core::Vector<uint32_t> jobSlots_{};
    Core::Vector<uint32_t> movedLastFrame_{};
    bool bPoseOverflowLogged_{false};
    uint64_t frame_{0};
};
} // Engine

#endif //WILL_ENGINE_DEFORM_STORE_H
