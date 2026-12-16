//
// Created by William on 2026-02-26.
//

#ifndef WILL_ENGINE_COMPONENT_REGISTRY_H
#define WILL_ENGINE_COMPONENT_REGISTRY_H

#include "component_editor.h"
#include "core/string_id.h"
#include "engine/core/registry.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "engine/components/core_components.h"
#include "engine/reflection/reflection_entity_refs.h"
#include "engine/reflection/reflection_serialize.h"
#include "engine/editor/reflected_inspector.h"


namespace Engine
{
template<DataComponent T> requires NamedComponent<T>
void RegisterComponent(Engine::ComponentRegistry& componentRegistry, Origin origin, bool hidden, bool hideInInspector)
{
    static_assert(ReflectedSerializable<T>, "data components must be reflected, with FieldTraits for every field type");
    if constexpr (requires { &T::Sanitize; }) { static_assert(Core::HasSanitize<T>, "Sanitize has the wrong signature"); }
    CheckComponentHooks<T>();
    auto typeId = TypeSID<T>();
    auto index = componentRegistry.registry.Size();
    assert(componentRegistry.registryMapping.Find(typeId) == nullptr && "COMPONENT_NAME collision");
    componentRegistry.registry.PushBack({
        typeId,
        ComponentName<T>(),
        [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry& reg, entt::entity e, Core::TextWriter& w) {
            SerializeFields(reg.Get<T>(e), w);
        },
        [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e, const Core::TextReader& r) {
            T comp{};
            DeserializeFields(comp, r);
            reg.Set<T>(e, std::move(comp));
        },
        [](const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& reg, entt::entity e) -> bool {
            if constexpr (HasCanAdd<T>) {
                return T::CanAdd(ctx, state, reg, e);
            }
            else {
                return true;
            }
        },
        [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e) {
            T a = reg.GetOrAdd<T>(e);
        },
        [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e) {
            reg.Remove<T>(e);
        },
        [](Engine::EngineContext*, Engine::EngineState*, const Engine::SystemRegistry& srcReg, entt::entity srcEntity, Engine::SystemRegistry& dstReg, entt::entity dstEntity) {
            dstReg.Set<T>(dstEntity, srcReg.Get<T>(srcEntity));
        },
        [](Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* n) {
            if constexpr (HasDrawEditor<T>) {
                return T::DrawEditor(ctx, state, registry, edit, n);
            }
            else {
                return DrawReflectedComponentEditor<T>(ctx, state, registry, edit, n);
            }
        },
        [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry& reg, entt::entity e) -> bool {
            return reg.Has<T>(e);
        },
        origin,
        hidden,
        hideInInspector
    });

    componentRegistry.registry[index].restore = [](Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& reg, entt::entity e, const Core::TextReader& r) {
        T fresh{};
        DeserializeFields(fresh, r);
        T& live = reg.GetMut<T>(e);
        Core::ForEachField<T>([&live, &fresh](const auto& f) { AssignValue(live.*f.member, fresh.*f.member); });
        if constexpr (HasOnEditCommit<T>) {
            T::OnEditCommit(ctx, state, reg, e);
        }
    };

    componentRegistry.registry[index].fillDefaults = [](const Core::TextReader& r, Core::TextWriter& w) {
        T comp{};
        DeserializeFields(comp, r);
        SerializeFields(comp, w);
    };

    componentRegistry.registry[index].propagate = [](Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& reg, entt::entity e, const Core::TextReader& before, const Core::TextReader& after) -> bool {
        T b{};
        T a{};
        DeserializeFields(b, before);
        DeserializeFields(a, after);
        if (DeepEqual(b, a)) { return false; }
        T& live = reg.GetMut<T>(e);
        T updated = live;
        PropagateDiff(updated, b, a);
        if (DeepEqual(updated, live)) { return false; }
        Core::ForEachField<T>([&live, &updated](const auto& f) { AssignValue(live.*f.member, updated.*f.member); });
        if constexpr (HasOnEditCommit<T>) {
            T::OnEditCommit(ctx, state, reg, e);
        }
        return true;
    };

    if constexpr (ContainsEntityRef<T>()) {
        componentRegistry.registry[index].remapEntityRefs = [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e, Core::Span<const StringID> from, Core::Span<const StringID> to) {
            ForEachEntityRef(reg.GetMut<T>(e), [&from, &to](EntityRef& ref) {
                for (size_t i = 0; i < from.Size(); ++i) {
                    if (ref.stableId == from[i]) {
                        ref = EntityRef{to[i]};
                        return;
                    }
                }
            });
        };
    }

#if WILL_EDITOR
    if constexpr (HasEditorIcon<T>) {
        componentRegistry.registry[index].gatherEditorIcons = [](Engine::SystemRegistry& reg) {
            for (const auto& [entity, component, world] : reg.View<T, Component::RenderWorldTransformRuntime>().each()) {
                Vec3 position = world.translation;
                if constexpr (HasEditorIconOffset<T>) { position += component.EditorIconOffset(); }
                PushEditorIcon(reg, entity, position, T::EDITOR_ICON);
            }
        };
    }
#endif

    componentRegistry.registry[index].bMovesEntity = MovesEntity<T>;
    componentRegistry.registry[index].bInstanceOnly = InstanceOnly<T>;
    componentRegistry.registryMapping[typeId] = index;
}

template<TagComponent T> requires NamedComponent<T>
void RegisterComponent(Engine::ComponentRegistry& componentRegistry, Origin origin, bool hidden, bool hideInInspector)
{
    CheckComponentHooks<T>();
    auto typeId = TypeSID<T>();
    auto index = componentRegistry.registry.Size();
    assert(componentRegistry.registryMapping.Find(typeId) == nullptr && "COMPONENT_NAME collision");
    componentRegistry.registry.PushBack({
        typeId,
        ComponentName<T>(),
        [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry&, entt::entity, Core::TextWriter&) {},
        [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e, const Core::TextReader&) {
            (void) reg.GetOrAdd<T>(e);
        },
        [](const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& reg, entt::entity e) -> bool {
            if constexpr (HasCanAdd<T>) {
                return T::CanAdd(ctx, state, reg, e);
            }
            else {
                return true;
            }
        },
        [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e) {
            reg.GetOrAdd<T>(e);
        },
        [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e) {
            reg.Remove<T>(e);
        },
        [](Engine::EngineContext*, Engine::EngineState*, const Engine::SystemRegistry&, entt::entity, Engine::SystemRegistry& dstReg, entt::entity dstEntity) {
            (void) dstReg.GetOrAdd<T>(dstEntity);
        },
        [](Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* n) {
            if constexpr (HasDrawEditor<T>) {
                return T::DrawEditor(ctx, state, registry, edit, n);
            }
            else {
                return DefaultDrawComponentEditor(n);
            }
        },
        [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry& reg, entt::entity e) -> bool {
            return reg.Has<T>(e);
        },
        origin,
        hidden,
        hideInInspector
    });
    componentRegistry.registry[index].bMovesEntity = MovesEntity<T>;
    componentRegistry.registryMapping[typeId] = index;
}

/**
 * Saves the reflected fields (leave cache fields unreflected), or presence for a fieldless type.
 * SerializeRuntime/DeserializeRuntime replace both, for state that lives outside the ECS, such as in the physics world.
 */
template<NamedComponent T>
void RegisterRuntimeState(Engine::ComponentRegistry& componentRegistry, Origin origin)
{
    auto typeId = TypeSID<T>();
    assert(componentRegistry.runtimeStateMapping.Find(typeId) == nullptr && componentRegistry.registryMapping.Find(typeId) == nullptr && "COMPONENT_NAME collision");
    RuntimeStateEntry entry{
        .typeId = typeId,
        .name = ComponentName<T>(),
        .has = [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry& reg, entt::entity e) -> bool { return reg.Has<T>(e); },
        .origin = origin,
    };
    if constexpr (requires { &T::SerializeRuntime; } || requires { &T::DeserializeRuntime; }) {
        static_assert(HasSerializeRuntime<T> && HasDeserializeRuntime<T>, "SerializeRuntime and DeserializeRuntime come as a pair, with the RuntimeStateEntry signatures");
        entry.serialize = &T::SerializeRuntime;
        entry.deserialize = &T::DeserializeRuntime;
    }
    else if constexpr (TagComponent<T>) {
        entry.serialize = [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry&, entt::entity, Core::TextWriter&) {};
        entry.deserialize = [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e, const Core::TextReader&) { (void) reg.GetOrAdd<T>(e); };
    }
    else {
        static_assert(ReflectedSerializable<T>, "runtime state must reflect its state fields, with FieldTraits for every field type");
        entry.serialize = [](const Engine::EngineContext*, const Engine::EngineState*, const Engine::SystemRegistry& reg, entt::entity e, Core::TextWriter& w) { SerializeFields(reg.Get<T>(e), w); };
        entry.deserialize = [](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& reg, entt::entity e, const Core::TextReader& r) { DeserializeFields(reg.GetOrAdd<T>(e), r); };
    }
    componentRegistry.runtimeStateMapping[typeId] = componentRegistry.runtimeState.Size();
    componentRegistry.runtimeState.PushBack(entry);
}

void RegisterEngineComponents(Engine::ComponentRegistry& componentRegistry);
} // Engine

#endif //WILL_ENGINE_COMPONENT_REGISTRY_H
