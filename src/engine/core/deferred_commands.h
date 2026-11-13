//
// Created by William on 2026-10-27.
//

#ifndef WILL_ENGINE_DEFERRED_COMMANDS_H
#define WILL_ENGINE_DEFERRED_COMMANDS_H

#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>
#include <utility>

#include <entt/entt.hpp>

#include "core/string_id.h"
#include "core/containers/vector.h"
#include "engine/components/component_identity.h"
#include "engine/core/access_check.h"

namespace Core
{
class TlsfAllocator;
}

namespace Engine
{
class Registry;

/** Structural registry calls recorded by a non-exclusive system; the graph applies them in record order after the system's wave. */
class DeferredCommands
{
public:
    using ApplyFn = void(*)(Registry& registry, entt::entity entity, void* payload);

    DeferredCommands() = default;
    DeferredCommands(const DeferredCommands&) = delete;
    DeferredCommands& operator=(const DeferredCommands&) = delete;
    ~DeferredCommands();

    void Init(Core::TlsfAllocator* allocator_);

    template<typename T, typename... Args>
    void Set(entt::entity entity, Args&&... args)
    {
        if constexpr (std::is_empty_v<T>) {
            Push(&ApplySet<T>, entity, 0);
        }
        else {
            void* payload = Push(&ApplySet<T>, entity, sizeof(T), false, TypeId<T>(), sizeof...(Args) == 0);
            if constexpr (std::is_aggregate_v<T>) { new(payload) T{std::forward<Args>(args)...}; }
            else { new(payload) T(std::forward<Args>(args)...); }
        }
    }

    template<typename... T>
    void Remove(entt::entity entity) { (Push(&ApplyRemove<T>, entity, 0, true, TypeId<T>()), ...); }

    void Destroy(entt::entity entity) { Push(nullptr, entity, 0); }

    /** Records a call to fn at apply time; fn owns destroying the payload. bRemove runs it with the removes, ahead of every Set; removedType names what it removes for AccessCheck. */
    template<typename T>
    void Record(ApplyFn fn, entt::entity entity, T&& payload, bool bRemove = false, StringID removedType = {})
    {
        using Payload = std::remove_cvref_t<T>;
        new(Push(fn, entity, sizeof(Payload), bRemove, removedType)) Payload(std::forward<T>(payload));
    }

    template<typename T>
    static StringID TypeId()
    {
        if constexpr (NamedComponent<T>) { return AccessId<T>(); }
        else { return {}; }
    }

    /** Appends from's records after this buffer's without moving them, leaving from empty; from takes this buffer's spare chunks in exchange. */
    void Splice(DeferredCommands& from);

    void ApplyRemoves(Registry& registry) { ApplyPhase(registry, true); }

    void ApplyChanges(Registry& registry) { ApplyPhase(registry, false); }

    /** Empties the buffer. */
    void ApplyDestroys(Registry& registry);

    [[nodiscard]] bool IsEmpty() const { return chunks.IsEmpty() || (current == 0 && chunks[0].used == 0); }

#if WILL_ACCESS_CHECK
    /**
     * In record order, calls fn(type, entity, bRemove, bDefault) for every Set of a named, non-empty component and every Remove or ClearDeferred of a named one.
     * A ClearDeferred has a null entity; bDefault when a Set passed no arguments.
     */
    template<typename Fn>
    void ForEachRecord(Fn&& fn) const
    {
        for (uint32_t c = 0; c < chunks.Size() && c <= current; ++c) {
            const Chunk& chunk = chunks[c];
            for (uint32_t offset = 0; offset < chunk.used;) {
                const auto* header = reinterpret_cast<const RecordHeader*>(chunk.data + offset);
                if (header->type.IsValid()) { fn(header->type, header->entity, header->bRemove != 0, header->bDefaultSet); }
                offset += header->stride;
            }
        }
    }
#endif

private:
    static constexpr size_t RECORD_ALIGN = 16;
    static constexpr uint32_t CHUNK_BYTES = 16 * 1024;

    struct alignas(RECORD_ALIGN) RecordHeader
    {
        ApplyFn apply; // null for a destroy

        entt::entity entity;
        uint32_t stride : 31;
        uint32_t bRemove : 1;
#if WILL_ACCESS_CHECK
        StringID type;
        bool bDefaultSet;
#endif
    };

    struct Chunk
    {
        std::byte* data{nullptr};
        uint32_t used{0};
        uint32_t capacity{0};
    };

    void* Push(ApplyFn fn, entt::entity entity, size_t payloadSize, bool bRemove = false, StringID type = {}, bool bDefaultSet = false);

    void ApplyPhase(Registry& registry, bool bRemoves);

    template<typename T>
    static void ApplySet(Registry& registry, entt::entity entity, void* payload);

    template<typename... T>
    static void ApplyRemove(Registry& registry, entt::entity entity, void* payload);

    Core::TlsfAllocator* allocator{nullptr};
    Core::Vector<Chunk> chunks;
    uint32_t current{0};
};

/** Every buffer's removes, then every buffer's changes in order, then every buffer's destroys; so a Set survives a Remove of the same wave. Records for entities destroyed since recording are skipped. */
void ApplyDeferredCommands(Registry& registry, DeferredCommands* const* buffers, uint32_t count);
} // Engine

#endif //WILL_ENGINE_DEFERRED_COMMANDS_H
