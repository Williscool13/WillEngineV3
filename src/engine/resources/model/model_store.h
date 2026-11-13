//
// Created by William on 2026-08-08.
//

#ifndef WILL_ENGINE_MODEL_STORE_H
#define WILL_ENGINE_MODEL_STORE_H

#include <cstdint>
#include <cstring>

#include "core/containers/vector.h"
#include "core/containers/virtual_array.h"
#include "core/memory/dirty_bits.h"
#include "core/memory/range_allocator.h"
#include "render/interface/render_interface.h"
#include "render/shaders/model_interop.h"

namespace Engine
{
inline constexpr uint32_t MAX_MODEL_SLOTS = 1024 * 1024;

/**
 * Persistent store of model matrices in a stable slot space, independent of the instance slot space.
 * A RangeAllocator hands out contiguous runs of slots (one slot per unique source node for meshes; anything may hold slots with no instance attached).
 * Each slot owns rows in the one GPU model table every frame shares: a dynamic slot one row per frame in flight, of which a frame reads its own;
 * a static slot one row, uploaded once and then never written while frames may read it, so a static slot that changes is promoted to dynamic rows (MakeDynamic).
 * Rows of a freed or reallocated slot are reused only once no frame in flight can read them. Not thread-safe, except SetModelConcurrent against itself.
 */
class ModelStore
{
public:
    static constexpr const char* COMPONENT_NAME = "ModelStore";

    static constexpr uint32_t DYNAMIC_ROWS = Render::FRAME_BUFFER_COUNT;
    static constexpr uint32_t REUSE_DELAY_FRAMES = Render::FRAME_BUFFER_COUNT;
    static constexpr uint32_t INVALID_ROW = ~0u;

    using Range = Core::RangeAllocator::Range;

    void Init(uint32_t capacity, Core::TlsfAllocator* alloc, Core::VirtualMemoryManager* vm, Core::AllocTag tag = Core::AllocTag::RenderMesh);

    Range Allocate(uint32_t count, bool bDynamic);

    void Free(Range& range);

    /** Moves a static range to fresh dynamic rows, keeping its models; the owner then marks its instances dirty so they pick up the new rows. */
    void MakeDynamic(const Range& range);

    /** False when the slot is static, already uploaded and the model differs: the caller must MakeDynamic the slot's range first. */
    bool SetModel(uint32_t slot, const Model& model) { return Write(slot, model, false); }

    bool SetModelConcurrent(uint32_t slot, const Model& model) { return Write(slot, model, true); }

    const Model& GetModel(uint32_t slot) const { return models_[slot]; }

    /** First GPU row of the slot; a dynamic slot's frame reads this plus SceneData::modelCopy. */
    [[nodiscard]] uint32_t Row(uint32_t slot) const { return rows_[slot] & ROW_MASK; }

    [[nodiscard]] bool IsDynamic(uint32_t slot) const { return (rows_[slot] & DYNAMIC_BIT) != 0; }

    /** Once per render frame before draining: releases rows no frame in flight can still read. */
    void Tick(uint64_t frame);

    /** emit(row, model, bDynamic) for every slot to upload this frame: dynamic slots changed since this set last drained, static slots not yet uploaded. */
    template<typename Fn>
    void DrainDirty(uint32_t setIndex, Fn&& emit)
    {
        dirty_.Drain(setIndex, GetWatermark(), [&](uint32_t offset, uint32_t count) {
            for (uint32_t slot = offset; slot < offset + count; ++slot) {
                if (rows_[slot] != INVALID_ROW && IsDynamic(slot)) { emit(Row(slot), models_[slot], true); }
            }
        });
        staticPending_.Drain(0, GetWatermark(), [&](uint32_t offset, uint32_t count) {
            for (uint32_t slot = offset; slot < offset + count; ++slot) {
                if (rows_[slot] == INVALID_ROW || IsDynamic(slot)) { continue; }
                rows_[slot] |= PUBLISHED_BIT;
                emit(Row(slot), models_[slot], false);
            }
        });
    }

    /** Re-emits every live slot on the next drain of every host slot. Debug repair for a mutation that skipped SetModel; rewrites static rows in place. */
    void MarkAllDirty()
    {
        dirty_.MarkRange(0, GetWatermark());
        staticPending_.MarkRange(0, GetWatermark());
    }

    [[nodiscard]] uint32_t GetWatermark() const { return slots_.GetWatermark(); }
    [[nodiscard]] uint32_t GetRowWatermark() const { return rowAllocator_.GetWatermark(); }
    [[nodiscard]] Core::RangeAllocator::Stats GetStats() const { return slots_.GetStats(); }
    [[nodiscard]] bool IsInitialized() const { return slots_.IsInitialized(); }

private:
    static constexpr uint32_t DYNAMIC_BIT = 1u << 31;
    static constexpr uint32_t PUBLISHED_BIT = 1u << 30;
    static constexpr uint32_t ROW_MASK = PUBLISHED_BIT - 1;

    struct PendingFree
    {
        Range rows{};
        uint64_t frame{0};
    };

    bool Write(uint32_t slot, const Model& model, bool bConcurrent)
    {
        if (IsDynamic(slot)) {
            models_[slot] = model;
            if (bConcurrent) { dirty_.MarkConcurrent(slot); }
            else { dirty_.Mark(slot); }
            return true;
        }
        Model still = model;
        still.prevModelMatrix = still.modelMatrix;
        if ((rows_[slot] & PUBLISHED_BIT) != 0) { return memcmp(&still, &models_[slot], sizeof(Model)) == 0; }
        models_[slot] = still;
        if (bConcurrent) { staticPending_.MarkConcurrent(slot); }
        else { staticPending_.Mark(slot); }
        return true;
    }

    void Retire(const Range& range);

    [[nodiscard]] Range AllocateRows(uint32_t count, bool bDynamic);

    Core::VirtualArray<Model> models_{};
    Core::VirtualArray<uint32_t> rows_{};
    Core::RangeAllocator slots_{};
    Core::RangeAllocator rowAllocator_{};
    Core::DirtyBits dirty_{};
    Core::DirtyBits staticPending_{};
    Core::Vector<PendingFree> pendingFrees_{};
    uint64_t frame_{0};
};
} // Engine

#endif //WILL_ENGINE_MODEL_STORE_H
