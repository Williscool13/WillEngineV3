//
// Created by William on 2026-09-28.
//

#include "undo_stack.h"

#include <cstring>

#include "engine/engine_api.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/scene_components.h"
#include "engine/editor/editor_systems.h"
#include "engine/systems/scene_system.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"

namespace Engine
{
UndoStack::UndoStack(Core::TlsfAllocator* allocator)
    : allocator(allocator),
      undo(allocator, Core::AllocTag::EngineState),
      redo(allocator, Core::AllocTag::EngineState)
{}

static const ComponentEntry* FindEntry(const EngineState* state, StringID typeId)
{
    const size_t* index = state->componentRegistry.registryMapping.Find(typeId);
    return index ? &state->componentRegistry.registry[*index] : nullptr;
}

static uint32_t AppendSnapshot(const EngineContext* ctx, const EngineState* state, const Engine::SystemRegistry& registry, const ComponentEntry& entry, entt::entity e, Core::Vector<std::byte>& data, uint32_t& outSize)
{
    const auto offset = static_cast<uint32_t>(data.Size());
    Core::TextWriter writer(data);
    entry.serialize(ctx, state, registry, e, writer);
    outSize = static_cast<uint32_t>(data.Size()) - offset;
    return offset;
}

void UndoStack::Begin(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID typeId, Core::Span<const entt::entity> targets)
{
    if (bPending && pending.typeId == typeId) { return; }
    if (bPending) {
        End(ctx, state, registry, pending.typeId);
    }

    const ComponentEntry* entry = FindEntry(state, typeId);
    if (entry == nullptr) { return; }

    pending = UndoRecord{typeId, Core::Vector<UndoEntry>(allocator, Core::AllocTag::EngineState), Core::Vector<std::byte>(allocator, Core::AllocTag::EngineState)};
    bPending = true;
    for (const entt::entity e : targets) {
        const auto* stable = registry.TryGet<Component::StableIdComponent>(e);
        if (stable == nullptr || !entry->has(ctx, state, registry, e)) { continue; }
        UndoEntry& u = pending.entries.EmplaceBack();
        u.stableId = stable->id;
        u.beforeOffset = AppendSnapshot(ctx, state, registry, *entry, e, pending.data, u.beforeSize);
    }
}

void UndoStack::End(EngineContext* ctx, EngineState* state, SystemRegistry& registry, StringID typeId)
{
    if (!bPending || pending.typeId != typeId) { return; }
    bPending = false;

    const ComponentEntry* entry = FindEntry(state, typeId);
    if (entry == nullptr) { return; }

    bool bChanged = false;
    for (UndoEntry& u : pending.entries) {
        const entt::entity e = FindEntity(state, u.stableId, registry);
        if (e == entt::null || !entry->has(ctx, state, registry, e)) { continue; }
        u.afterOffset = AppendSnapshot(ctx, state, registry, *entry, e, pending.data, u.afterSize);
        const bool bEntityChanged = u.beforeSize != u.afterSize || memcmp(pending.data.Data() + u.beforeOffset, pending.data.Data() + u.afterOffset, u.beforeSize) != 0;
        if (bEntityChanged) {
            if (const auto* sc = registry.TryGet<Component::SceneRuntime>(e)) {
                MarkSceneModified(state, sc->sceneId);
            }
        }
        bChanged |= bEntityChanged;
    }
    if (bChanged) {
        Push(std::move(pending));
    }
}

void UndoStack::Tick(EngineContext* ctx, EngineState* state, SystemRegistry& registry, bool bAnyItemActive)
{
    if (bPending && !bAnyItemActive) {
        End(ctx, state, registry, pending.typeId);
    }
}

void UndoStack::Push(UndoRecord&& record)
{
    if (undo.Size() == MAX_RECORDS) {
        undo.RemoveAt(0);
    }
    undo.PushBack(std::move(record));
    redo.Clear();
}

void UndoStack::Apply(EngineContext* ctx, EngineState* state, SystemRegistry& registry, const UndoRecord& record, bool bBefore)
{
    const ComponentEntry* entry = FindEntry(state, record.typeId);
    if (entry == nullptr || entry->restore == nullptr) { return; }

    for (const UndoEntry& u : record.entries) {
        const entt::entity e = FindEntity(state, u.stableId, registry);
        if (e == entt::null || !entry->has(ctx, state, registry, e)) { continue; }
        const uint32_t offset = bBefore ? u.beforeOffset : u.afterOffset;
        const uint32_t size = bBefore ? u.beforeSize : u.afterSize;
        entry->restore(ctx, state, registry, e, Core::TextReader(record.data.Data() + offset, size));
        if (auto* sc = registry.TryGet<Component::SceneRuntime>(e)) {
            MarkSceneModified(state, sc->sceneId);
        }
    }
}

bool UndoStack::Undo(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    if (undo.IsEmpty()) { return false; }
    bPending = false;
    UndoRecord record = undo.PopBackValue();
    Apply(ctx, state, registry, record, true);
    redo.PushBack(std::move(record));
    return true;
}

bool UndoStack::Redo(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    if (redo.IsEmpty()) { return false; }
    bPending = false;
    UndoRecord record = redo.PopBackValue();
    Apply(ctx, state, registry, record, false);
    undo.PushBack(std::move(record));
    return true;
}

void UndoStack::Clear()
{
    undo.Clear();
    redo.Clear();
    bPending = false;
}
}
