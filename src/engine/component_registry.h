//
// Created by William on 2026-08-01.
//

#ifndef WILL_ENGINE_ENGINE_COMPONENT_REGISTRY_H
#define WILL_ENGINE_ENGINE_COMPONENT_REGISTRY_H

#include "core/containers/map.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/string_id.h"
#include "core/types/math.h"
#include "engine/core/origin.h"
#include "engine/core/registry.h"

namespace Core
{
class TextWriter;
class TextReader;
}

namespace Engine
{
class EditContext;

struct ComponentEditorResult {
    bool bRequestRemoval{false};
};

using SerializeFn = void(*)(const EngineContext*, const EngineState*, const SystemRegistry&, entt::entity, Core::TextWriter&);
using DeserializeFn = void(*)(EngineContext*, EngineState*, SystemRegistry&, entt::entity, const Core::TextReader&);
using HasComponentFn = bool(*)(const EngineContext*, const EngineState*, const SystemRegistry&, entt::entity);
using CanAddComponentFn = bool(*)(const EngineContext*, const EngineState*, const SystemRegistry&, entt::entity);
using EmplaceDefaultFn = void(*)(EngineContext*, EngineState*, SystemRegistry&, entt::entity);
using RemoveComponentFn = void(*)(EngineContext*, EngineState*, SystemRegistry&, entt::entity);
using CopyComponentFn = void(*)(EngineContext*, EngineState*, const SystemRegistry&, entt::entity, SystemRegistry&, entt::entity);
using DrawEditorFn = ComponentEditorResult(*)(EngineContext*, EngineState*, SystemRegistry&, EditContext&, const char*);
using RestoreFn = void(*)(EngineContext*, EngineState*, SystemRegistry&, entt::entity, const Core::TextReader&);
using FillDefaultsFn =void(*)(const Core::TextReader&, Core::TextWriter&);
using PropagateFn = bool(*)(EngineContext*, EngineState*, SystemRegistry&, entt::entity, const Core::TextReader&, const Core::TextReader&);
/** Pushes a billboard for every entity holding the component; the engine calls it in Edit mode only. */
using GatherEditorIconsFn = void(*)(SystemRegistry&);
/** Points each EntityRef naming from[i] at to[i]. */
using RemapEntityRefsFn = void(*)(EngineContext*, EngineState*, SystemRegistry&, entt::entity, Core::Span<const StringID> from, Core::Span<const StringID> to);

/** A component declaring `static constexpr EditorIcon EDITOR_ICON` gets a billboard in the Edit-mode viewport; `Vec3 EditorIconOffset() const` moves it off the entity origin. */
struct EditorIcon
{
    uint32_t textureIndex{};
    Vec4 color{1.0f};
};

void PushEditorIcon(SystemRegistry& registry, entt::entity entity, const Vec3& position, const EditorIcon& icon);

struct ComponentEntry
{
    StringID typeId{};
    const char* name{};
    SerializeFn serialize{};
    DeserializeFn deserialize{};
    CanAddComponentFn canAdd{};

    // Type erased fns
    EmplaceDefaultFn emplaceDefault{};
    RemoveComponentFn remove{};
    CopyComponentFn copy{};

    DrawEditorFn drawEditor{};
    HasComponentFn has{};

    Origin origin{Origin::Engine};

    /** Engine-managed components hidden from user-facing component lists (Add Component, filters). */
    bool hidden{false};

    /** Hide in Details inspector unless "Expose all" is enabled. */
    bool hideInInspector{false};

    // Undo/redo: copies snapshot fields onto the live component, then OnEditCommit
    RestoreFn restore{};
    FillDefaultsFn fillDefaults{};
    /** Writes each field that changed between before and after where the live component still holds before; true if anything changed. */
    PropagateFn propagate{};
    /** Null when the component holds no EntityRef. */
    RemapEntityRefsFn remapEntityRefs{};
    /** Null unless the component declares EDITOR_ICON. */
    GatherEditorIconsFn gatherEditorIcons{};

    bool bMovesEntity{false};
    bool bInstanceOnly{false};
};

/** State a runtime save writes; never in scene files, the inspector or undo. */
struct RuntimeStateEntry
{
    StringID typeId{};
    const char* name{};
    HasComponentFn has{};
    SerializeFn serialize{};
    DeserializeFn deserialize{};
    Origin origin{Origin::Engine};
};

struct ComponentRegistry
{
    ComponentRegistry() = default;

    explicit ComponentRegistry(Core::TlsfAllocator* allocator);

    ~ComponentRegistry() = default;

    Core::Vector<ComponentEntry> registry{};
    Core::Map<StringID, size_t> registryMapping{};

    Core::Vector<RuntimeStateEntry> runtimeState{};
    Core::Map<StringID, size_t> runtimeStateMapping{};
};

void ClearGameComponents(ComponentRegistry& componentRegistry);
} // Engine

#endif //WILL_ENGINE_ENGINE_COMPONENT_REGISTRY_H
