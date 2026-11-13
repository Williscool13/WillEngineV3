//
// Created by William on 2026-08-08.
//

#include "engine/resources/model/model_store.h"

#include "utils/logging/log.h"

namespace Engine
{
void ModelStore::Init(uint32_t capacity, Core::TlsfAllocator* alloc, Core::VirtualMemoryManager* vm, Core::AllocTag tag)
{
    models_ = Core::VirtualArray<Model>(vm, tag, capacity, "ModelStore");
    rows_ = Core::VirtualArray<uint32_t>(vm, tag, capacity, "ModelStoreRows");
    slots_.Init(capacity, alloc, tag, "ModelStore");
    rowAllocator_.Init(capacity * DYNAMIC_ROWS, alloc, tag, "ModelStoreRows");
    dirty_.Init(capacity, Render::FRAME_BUFFER_COUNT, alloc, tag);
    staticPending_.Init(capacity, 1, alloc, tag);
    pendingFrees_ = Core::Vector<PendingFree>(alloc, tag);
}

ModelStore::Range ModelStore::AllocateRows(uint32_t count, bool bDynamic)
{
    const Range rows = rowAllocator_.Allocate(count * (bDynamic ? DYNAMIC_ROWS : 1));
    if (!rows.IsValid()) { LOG_ERROR(Engine, "Model table full; cannot allocate {} rows", count * (bDynamic ? DYNAMIC_ROWS : 1)); }
    return rows;
}

ModelStore::Range ModelStore::Allocate(uint32_t count, bool bDynamic)
{
    if (count == 0) { return {}; }
    const Range rows = AllocateRows(count, bDynamic);
    if (!rows.IsValid()) { return {}; }
    const Range range = slots_.Allocate(count);
    if (!range.IsValid()) {
        rowAllocator_.Free(rows);
        LOG_ERROR(Engine, "Model store full; cannot allocate {} model slots", count);
        return {};
    }
    models_.EnsureCommitted(slots_.GetWatermark());
    rows_.EnsureCommitted(slots_.GetWatermark());
    const uint32_t stride = bDynamic ? DYNAMIC_ROWS : 1;
    for (uint32_t i = 0; i < count; ++i) {
        rows_[range.offset + i] = (rows.offset + i * stride) | (bDynamic ? DYNAMIC_BIT : 0);
        SetModel(range.offset + i, Model{});
    }
    return range;
}

void ModelStore::Retire(const Range& range)
{
    const uint32_t stride = IsDynamic(range.offset) ? DYNAMIC_ROWS : 1;
    pendingFrees_.PushBack({.rows = {Row(range.offset), range.count * stride}, .frame = frame_});
}

void ModelStore::MakeDynamic(const Range& range)
{
    if (!range.IsValid() || IsDynamic(range.offset)) { return; }
    const Range rows = AllocateRows(range.count, true);
    if (!rows.IsValid()) { return; }
    Retire(range);
    for (uint32_t i = 0; i < range.count; ++i) {
        const uint32_t slot = range.offset + i;
        rows_[slot] = (rows.offset + i * DYNAMIC_ROWS) | DYNAMIC_BIT;
        dirty_.Mark(slot);
    }
}

void ModelStore::Free(Range& range)
{
    if (!range.IsValid()) { return; }
    Retire(range);
    for (uint32_t i = 0; i < range.count; ++i) { rows_[range.offset + i] = INVALID_ROW; }
    slots_.Free(range);
    models_.Trim(slots_.GetWatermark());
    rows_.Trim(slots_.GetWatermark());
    range = {};
}

void ModelStore::Tick(uint64_t frame)
{
    frame_ = frame;
    while (!pendingFrees_.IsEmpty() && frame_ - pendingFrees_[0].frame >= REUSE_DELAY_FRAMES) {
        rowAllocator_.Free(pendingFrees_[0].rows);
        pendingFrees_.RemoveAt(0);
    }
}
} // Engine
