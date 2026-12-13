//
// Created by William on 2026-01-30.
//

#include "editor_systems.h"

#include <algorithm>
#include <charconv>
#include <cassert>
#include <cstring>

#include <tracy/Tracy.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "engine/editor/debug_hotkeys.h"
#include "engine/editor/open_assets.h"
#include "engine/editor/editor_widgets.h"
#include "engine/editor/settings/graphics_settings.h"
#include "engine/editor/settings/input_settings.h"
#include "engine/editor/settings/physics_layer_settings.h"
#include "engine/input/engine_actions.h"
#include "engine/editor/editor_scene_panels.h"
#include "engine/editor/editor_materials.h"
#include "engine/editor/editor_multi_edit.h"
#include "engine/editor/edit_context.h"
#include "engine/components/component_types.h"
#include "engine/components/core_components.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/editor/editor_gizmo_helpers.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "engine/systems/runtime_save.h"
#include "engine/systems/scene_system.h"
#include "core/containers/arena_array.h"
#include "core/containers/arena_fixed_vector.h"
#include "engine/include/engine_context.h"
#include "engine/include/game_interface.h"
#include "engine/input/input_frame.h"
#include "core/math/constants.h"
#include "core/math/euler.h"
#include "engine/engine_api.h"
#include "engine/frame_pacing.h"
#include "engine/material_manager.h"
#include "engine/asset_manager.h"
#include "assets/ids/model_id.h"
#include "assets/resources/texture/texture.h"
#include "engine/components/fwd_components.h"
#include "engine/components/common_components.h"
#include "engine/components/editor_components.h"
#include "engine/components/scene_components.h"
#include "engine/components/render/light_components.h"
#include "engine/components/render/local_ddgi_volume_component.h"
#include "engine/components/render/reflection_probe_component.h"
#include "engine/components/render/static_mesh_primitive_component.h"
#include "engine/components/render/procedural_mesh_component.h"
#include "engine/components/render/spline_mesh_component.h"
#include "engine/components/render/text3d_component.h"
#include "engine/components/render/text_component.h"
#include "core/serialization/text_reader.h"
#include "core/serialization/text_writer.h"

namespace Engine
{
static bool HandleViewportSelection(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void HandleEditorHotkeys(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void DrawGameplayWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void DrawViewManipulatorAndOverlay(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void DrawToasts(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void DrawToolbar(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void DrawDetailsPanel(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const glm::vec3& centroid, int transformCount);

static void DrawSelectionGizmos(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const glm::mat4& view, const glm::mat4& proj, const glm::vec3& multiGizmoCentroid, bool bJustSelected);

static void DrawSceneStatsWindow(Engine::EngineState* state, Engine::SystemRegistry& registry);
static void DrawPerformanceWindow(Engine::EngineContext* ctx, Engine::EngineState* state);

static void DrawUndoHistoryWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

static void DrawComponentPanels(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry);

void MarkSceneModified(Engine::EngineState* state, StringID sceneId)
{
    ++state->editor.sceneEditGeneration;
    if (!state->editor.modifiedScenes.Contains(sceneId)) {
        state->editor.modifiedScenes.PushBack(sceneId);
    }
}

void SaveEditorScene(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, StringID sceneId)
{
    if (!ctx->bGameLoaded || IsRunning(state) || !registry.Assets().GetSceneCache().Contains(sceneId)) { return; }
    BeginOpenAssetWrite(state, OpenAssetKind::Scene, sceneId.id);
    SaveSceneToFile(ctx, state, registry, sceneId);
    EndOpenAssetWrite(state, OpenAssetKind::Scene, sceneId.id);
    state->editor.modifiedScenes.RemoveFirst(sceneId);
}

void SaveModifiedScenes(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Core::InlineVector<StringID, 8> modified = state->editor.modifiedScenes;
    for (StringID sceneId : modified) {
        SaveEditorScene(ctx, state, registry, sceneId);
    }
    MaterialManager& materials = registry.ServiceMut<MaterialManager>();
    const Core::Span<const Assets::MaterialID> unsaved = materials.GetUnsavedMaterials();
    Core::InlineVector<Assets::MaterialID, 64> unsavedMaterials;
    for (const Assets::MaterialID id : unsaved) { unsavedMaterials.PushBack(id); }
    for (const Assets::MaterialID id : unsavedMaterials) {
        ReleaseOpenAssetLock(state, OpenAssetKind::Material, id.id);
        materials.SaveMutableMaterial(id);
    }
}

bool HasUnsavedEdits(Engine::EngineState* state, const Engine::SystemRegistry& registry)
{
    return !state->editor.modifiedScenes.IsEmpty() || registry.Service<MaterialManager>().GetUnsavedMaterials().Size() > 0;
}

void MarkEntitiesModified(Engine::EngineState* state, Core::Span<entt::entity> entities, Engine::SystemRegistry& registry)
{
    for (auto e : entities) {
        if (auto* sc = registry.TryGet<Component::SceneRuntime>(e)) {
            MarkSceneModified(state, sc->sceneId);
        }
    }
}

static void SelectOnly(Engine::EngineState* state, Core::Span<const entt::entity> entities)
{
    state->editor.selectedFolders.Clear();
    state->editor.selectedEntities.Clear();
    for (entt::entity e : entities) { state->editor.selectedEntities.PushBack(e); }
}

static constexpr const char* ENTITY_CLIPBOARD_FORMAT = "WillEngine.Entities";
static constexpr uint32_t ENTITY_CLIPBOARD_VERSION = 1;

/** Sources without a listed ancestor come first, then every descendant; returns how many are top-level. */
static size_t CollectSubtrees(Engine::EngineState* state, Core::Span<const entt::entity> sources, Core::ArenaVector<entt::entity>& out, Engine::SystemRegistry& registry)
{
    auto hasListedAncestor = [&](entt::entity e) {
        for (int guard = 0; guard < 1024; ++guard) {
            const auto* h = registry.TryGet<Component::HierarchyComponent>(e);
            if (!h || !registry.Valid(h->parent)) { return false; }
            e = h->parent;
            if (std::ranges::find(sources, e) != sources.end()) { return true; }
        }
        return false;
    };
    for (entt::entity e : sources) {
        if (registry.Valid(e) && !registry.Has<Component::DoNotSerializeTag>(e) && !hasListedAncestor(e)) { out.PushBack(e); }
    }
    const size_t rootCount = out.Size();
    auto hierarchy = registry.View<Component::HierarchyComponent>();
    for (size_t i = 0; i < out.Size(); ++i) {
        for (auto [child, node] : hierarchy.each()) {
            if (node.parent == out[i] && !registry.Has<Component::DoNotSerializeTag>(child)) { out.PushBack(child); }
        }
    }
    return rootCount;
}

static void WriteEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<const entt::entity> entities, Core::Vector<std::byte>& out)
{
    Core::TextWriter w(out);
    w.Key("wentities", ENTITY_CLIPBOARD_VERSION);
    w.Count("entities", static_cast<uint32_t>(entities.Size()));
    for (entt::entity entity : entities) {
        w.BeginBlock("entity");
        for (Engine::ComponentEntry& entry : state->componentRegistry.registry) {
            if (!entry.has(ctx, state, registry, entity)) { continue; }
            w.BeginBlock(entry.typeId.id);
            entry.serialize(ctx, state, registry, entity, w);
            w.EndBlock();
        }
        w.EndBlock();
    }
}

/** Creates the written entities in the active scene with fresh ids, keeping their hierarchy, then selects the top-level ones. */
static void InstantiateEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Core::TextReader& reader)
{
    const StringID sceneId = state->scene.currentSceneId;
    if (!sceneId.IsValid() || reader.U64("wentities") != ENTITY_CLIPBOARD_VERSION) { return; }
    const auto stableKey = Core::ShortString::Format("%llu", Engine::TypeSID<Component::StableIdComponent>().id);

    Core::ArenaVector<entt::entity> created{&ctx->editorArena.Get(), 64};
    Core::ArenaVector<uint64_t> sourceIds{&ctx->editorArena.Get(), 64};
    reader.ForEachRecord("entities", [&](const Core::TextReader& entityReader) {
        const entt::entity entity = registry.Create();
        entityReader.ForEachBlock([&](std::string_view opener, const Core::TextReader& compReader) {
            uint64_t typeId = 0;
            std::from_chars(opener.data(), opener.data() + opener.size(), typeId);
            if (const size_t* index = state->componentRegistry.registryMapping.Find(StringID{typeId})) {
                state->componentRegistry.registry[*index].deserialize(ctx, state, registry, entity, compReader);
            }
        });
        registry.Set<Component::SceneRuntime>(entity, sceneId);
        created.PushBack(entity);
        sourceIds.PushBack(entityReader.Block(stableKey.c_str()).U64("id"));
    });
    if (created.IsEmpty()) { return; }

    // References between the copies point at the copies; references to anything else keep their target
    Core::ArenaVector<StringID> fromIds{&ctx->editorArena.Get(), created.Size()};
    Core::ArenaVector<StringID> toIds{&ctx->editorArena.Get(), created.Size()};
    for (size_t i = 0; i < created.Size(); ++i) {
        if (const auto* stable = registry.TryGet<Component::StableIdComponent>(created[i])) {
            fromIds.PushBack(StringID{sourceIds[i]});
            toIds.PushBack(stable->id);
        }
    }
    for (const entt::entity entity : created) {
        for (Engine::ComponentEntry& entry : state->componentRegistry.registry) {
            if (entry.remapEntityRefs && entry.has(ctx, state, registry, entity)) {
                entry.remapEntityRefs(ctx, state, registry, entity, fromIds, toIds);
            }
        }
    }

    Core::ArenaVector<entt::entity> roots{&ctx->editorArena.Get(), created.Size()};
    for (size_t i = 0; i < created.Size(); ++i) {
        const entt::entity entity = created[i];
        if (auto* volume = registry.TryGetMut<Component::LocalDDGIVolumeComponent>(entity)) {
            volume->volumeId = Random::NextU64();
        }
        if (auto* probe = registry.TryGetMut<Component::ReflectionProbeComponent>(entity)) {
            probe->probeId = Random::NextU64();
        }

        bool bRoot = true;
        if (auto* node = registry.TryGetMut<Component::HierarchyComponent>(entity)) {
            const auto it = std::ranges::find(sourceIds, node->parentStableId.id);
            const entt::entity existing = FindEntity(state, node->parentStableId, registry);
            const auto* existingScene = existing != entt::null ? registry.TryGet<Component::SceneRuntime>(existing) : nullptr;
            if (it != sourceIds.end()) {
                const entt::entity parent = created[static_cast<size_t>(it - sourceIds.begin())];
                node->parent = parent;
                node->parentStableId = registry.Get<Component::StableIdComponent>(parent).id;
                bRoot = false;
            }
            else if (existingScene && existingScene->sceneId == sceneId) {
                node->parent = existing;
            }
            else {
                registry.Remove<Component::HierarchyComponent>(entity);
            }
        }
        if (!bRoot) { continue; }
        if (auto* nameComp = registry.TryGetMut<Component::NameComponent>(entity)) {
            nameComp->name = GenerateIncrementedName(registry, sceneId, nameComp->name);
        }
        if (auto* stable = registry.TryGetMut<Component::StableIdComponent>(entity)) {
            stable->sortOrder = HighestSortOrderInScene(registry, sceneId) + 1;
        }
        roots.PushBack(entity);
    }

    state->bHierarchyOrderDirty = true;
    SelectOnly(state, roots);
    MarkSceneModified(state, sceneId);
}

void DuplicateEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<const entt::entity> sources)
{
    Core::ArenaVector<entt::entity> subtree{&ctx->editorArena.Get(), sources.Size() + 1};
    if (CollectSubtrees(state, sources, subtree, registry) == 0) { return; }
    Core::Vector<std::byte> text(&ctx->memoryManager->General(), Core::AllocTag::Editor);
    WriteEntities(ctx, state, registry, subtree, text);
    InstantiateEntities(ctx, state, registry, Core::TextReader(text.Data(), text.Size()));
}

void CopyEntitiesToClipboard(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<const entt::entity> sources)
{
    Core::ArenaVector<entt::entity> subtree{&ctx->editorArena.Get(), sources.Size() + 1};
    if (CollectSubtrees(state, sources, subtree, registry) == 0) { return; }
    Core::Vector<std::byte> text(&ctx->memoryManager->General(), Core::AllocTag::Editor);
    WriteEntities(ctx, state, registry, subtree, text);
    if (!ctx->setClipboardTextFn(std::string_view(reinterpret_cast<const char*>(text.Data()), text.Size()), ENTITY_CLIPBOARD_FORMAT)) {
        LOG_WARN(Engine, "Copy: the clipboard could not be written");
    }
}

void PasteEntitiesFromClipboard(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Core::Vector<char> text(&ctx->memoryManager->General(), Core::AllocTag::Editor);
    if (!ctx->getClipboardTextFn(text, ENTITY_CLIPBOARD_FORMAT)) { return; }
    InstantiateEntities(ctx, state, registry, Core::TextReader(text.Data(), text.Size()));
}

bool CanPasteEntities(Engine::EngineContext* ctx)
{
    return ctx->hasClipboardTextFn(ENTITY_CLIPBOARD_FORMAT);
}

void DeleteSelectedEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (state->editor.selectedEntities.IsEmpty()) { return; }
    Core::ArenaVector<entt::entity> doomed{&ctx->editorArena.Get(), state->editor.selectedEntities.Size() + 1};
    for (entt::entity entity : state->editor.selectedEntities) {
        if (registry.Valid(entity)) { doomed.PushBack(entity); }
    }
    auto hierarchy = registry.View<Component::HierarchyComponent>();
    for (size_t i = 0; i < doomed.Size(); ++i) {
        for (auto [child, node] : hierarchy.each()) {
            if (node.parent == doomed[i] && std::ranges::find(doomed, child) == doomed.end()) { doomed.PushBack(child); }
        }
    }
    for (size_t i = doomed.Size(); i-- > 0;) {
        registry.Destroy(doomed[i]);
    }
    state->editor.selectedEntities.Clear();
    state->bHierarchyOrderDirty = true;
    MarkSceneModified(state, state->scene.currentSceneId);
}

entt::entity GroupEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Core::Span<const entt::entity> entities)
{
    auto inSet = [&](entt::entity e) { return std::ranges::find(entities, e) != entities.end(); };
    auto hasAncestorInSet = [&](entt::entity e) {
        for (int guard = 0; guard < 1024; ++guard) {
            const auto* h = registry.TryGet<Component::HierarchyComponent>(e);
            if (!h || !registry.Valid(h->parent)) { return false; }
            e = h->parent;
            if (inSet(e)) { return true; }
        }
        return false;
    };

    auto roots = Core::ArenaFixedVector<entt::entity>(&ctx->editorArena.Get(), entities.Size() + 1);
    for (entt::entity e : entities) {
        if (registry.Valid(e) && registry.Has<Component::TransformComponent>(e) && !hasAncestorInSet(e)) { roots.PushBack(e); }
    }
    if (roots.IsEmpty() || !state->scene.currentSceneId.IsValid()) { return entt::null; }

    std::ranges::sort(roots, [&](entt::entity a, entt::entity b) {
        return registry.Get<Component::StableIdComponent>(a).sortOrder < registry.Get<Component::StableIdComponent>(b).sortOrder;
    });
    const entt::entity anchor = roots[0];

    Vec3 center{0.0f};
    for (entt::entity e : roots) { center += Component::ComputeWorldTransform(registry, e).translation; }
    center /= static_cast<float>(roots.Size());

    const entt::entity group = CreateSceneEntity(state, registry);
    registry.GetMut<Component::NameComponent>(group).name = GenerateIncrementedName(registry, state->scene.currentSceneId, Core::InlineString<128>("Group_0"));
    registry.GetMut<Component::TransformComponent>(group).translation = center;
    registry.GetMut<Component::StableIdComponent>(group).sortOrder = registry.Get<Component::StableIdComponent>(anchor).sortOrder;
    if (const auto* folder = registry.TryGet<Component::EntityFolderComponent>(anchor)) {
        registry.GetMut<Component::EntityFolderComponent>(group).folderId = folder->folderId;
    }
    if (const auto* h = registry.TryGet<Component::HierarchyComponent>(anchor); h && registry.Valid(h->parent)) {
        SetParent(state, group, h->parent, registry);
    }
    for (entt::entity e : roots) {
        SetParent(state, e, group, registry);
    }

    const entt::entity selection[] = {group};
    SelectOnly(state, selection);
    MarkSceneModified(state, state->scene.currentSceneId);
    return group;
}

entt::entity CreateChildEntity(Engine::EngineState* state, entt::entity parent, Engine::SystemRegistry& registry)
{
    if (!registry.Valid(parent) || !registry.Has<Component::TransformComponent>(parent) || !state->scene.currentSceneId.IsValid()) { return entt::null; }

    const entt::entity child = CreateSceneEntity(state, registry);
    if (const auto* folder = registry.TryGet<Component::EntityFolderComponent>(parent)) {
        registry.GetMut<Component::EntityFolderComponent>(child).folderId = folder->folderId;
    }
    SetParent(state, child, parent, registry);
    registry.GetMut<Component::TransformComponent>(child) = Component::TransformComponent{};
    registry.Set<Component::DirtyTransformRequest>(child);

    const entt::entity selection[] = {child};
    SelectOnly(state, selection);
    MarkSceneModified(state, state->scene.currentSceneId);
    return child;
}

void DrawMultiSelectEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const Vec3&, int transformCount)
{
    auto& entities = state->editor.selectedEntities;
    ImGui::Text("%zu entities selected", entities.Size());

    // Name
    if (ImGui::CollapsingHeader("Name##multi_name", ImGuiTreeNodeFlags_DefaultOpen)) {
        bool allHaveName = true;
        bool allSame = true;
        const char* firstName = nullptr;
        for (auto e : entities) {
            auto* nc = registry.TryGet<Component::NameComponent>(e);
            if (!nc) {
                allHaveName = false;
                break;
            }
            if (!firstName) {
                firstName = nc->name.c_str();
            }
            else if (strcmp(firstName, nc->name.c_str()) != 0) {
                allSame = false;
            }
        }

        if (allHaveName && firstName) {
            char buf[128];
            if (allSame) {
                strncpy_s(buf, firstName, sizeof(buf) - 1);
            }
            else {
                strncpy_s(buf, "...", sizeof(buf) - 1);
            }
            buf[sizeof(buf) - 1] = '\0';

            if (ImGui::InputText("Name##multi", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                const bool hasToken = MultiEdit::ContainsNameToken(buf);
                Engine::EditContext edit(ctx, state, registry, Core::Span<const entt::entity>(entities.Data(), entities.Size()));
                edit.Modify<Component::NameComponent>([&](Component::NameComponent& nc, uint32_t index) {
                    if (hasToken) {
                        MultiEdit::ExpandNameTemplate(nc.name, buf, static_cast<int>(index));
                    }
                    else {
                        nc.name = Core::InlineString<128>(buf);
                    }
                });
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Enter applies to every selected entity\n"
                                  "{S} -> selection index from 0 (Crate {S} -> Crate 0, Crate 1, ...)\n"
                                  "{R(a,b)} -> random int in [a,b) (Enemy_{R(0,5)} -> Enemy_3)\n"
                                  "Without a token every entity gets the same literal name");
            }
        }
        else {
            ImGui::TextDisabled("Not all entities have NameComponent");
        }
    }

    // Transform
    bool bTransformOpen = false;
    if (transformCount > 0) {
        bTransformOpen = ImGui::CollapsingHeader("Transform##multi_transform", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("(?)").x);
        ImGui::TextDisabled("(?)");
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Drag the colored strip to offset every entity\n"
                              "Enter an expression to set each entity's axis:\n"
                              "  5          set to 5\n"
                              "  x+1        current value plus 1\n"
                              "  *2  or  /2   scale the current value\n"
                              "  S*1.5      spread by selection index (from 0)\n"
                              "  x+S*1.5    spread from where each one is now\n"
                              "  2*x+1      scale then offset\n"
                              "  x+R(-1,1)  random float in [a,b)\n"
                              "Terms: number, x (current), S (index), R(a,b); + - * / with precedence, ( ), unary -");
        }
    }
    if (bTransformOpen) {
        glm::vec3 firstTrans{}, firstEuler{}, firstScale{};
        glm::quat firstRot{};
        glm::bvec3 sameTrans{true, true, true};
        bool allSameRot = true, allSameScale = true;
        bool first = true;
        for (auto e : entities) {
            auto* tf = registry.TryGet<Component::TransformComponent>(e);
            if (!tf) {
                continue;
            }
            if (first) {
                firstTrans = tf->translation;
                firstRot = tf->rotation;
                firstEuler = Core::Math::EulerDegrees(tf->rotation);
                firstScale = tf->scale;
                first = false;
            }
            else {
                for (int a = 0; a < 3; ++a) {
                    if (glm::abs(tf->translation[a] - firstTrans[a]) > POSITION_EPSILON) {
                        sameTrans[a] = false;
                    }
                }
                if (glm::dot(firstRot, tf->rotation) < 0.9999f) {
                    allSameRot = false;
                }
                if (glm::any(glm::epsilonNotEqual(firstScale, tf->scale, POSITION_EPSILON))) {
                    allSameScale = false;
                }
            }
        }

        const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
        const float labelColW = ImGui::CalcTextSize("Translation").x + ImGui::GetStyle().ItemSpacing.x;

        Engine::EditContext edit(ctx, state, registry, Core::Span<const entt::entity>(entities.Data(), entities.Size()));
        auto applyAxis = [&](int axis, const MultiEdit::FieldResult& r, auto&& get, auto&& set) {
            if (r.action == MultiEdit::FieldAction::Drag) {
                edit.Preview<Component::TransformComponent>([&](Component::TransformComponent& tf) { set(tf, axis, get(tf, axis) + r.dragDelta); });
            }
            else if (r.action == MultiEdit::FieldAction::Commit) {
                edit.Modify<Component::TransformComponent>([&](Component::TransformComponent& tf, uint32_t index) {
                    float v;
                    if (MultiEdit::EvaluateFloatField(r.expr, get(tf, axis), static_cast<int>(index), v)) {
                        set(tf, axis, v);
                    }
                });
            }
        };

        auto drawRow = [&](const char* label, const char* idBase, const glm::vec3& value, const glm::bvec3& same, float speed, auto&& get, auto&& set) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(labelColW);
            const float fieldW = (ImGui::GetContentRegionAvail().x - 2.0f * spacing) / 3.0f;
            const ImU32 colors[3] = {Editor::COLOR_AXIS_X, Editor::COLOR_AXIS_Y, Editor::COLOR_AXIS_Z};
            for (int a = 0; a < 3; ++a) {
                if (a > 0) {
                    ImGui::SameLine(0, spacing);
                }
                const auto id = Core::InlineString<32>::Format("%s%d", idBase, a);
                const MultiEdit::FieldResult r = MultiEdit::ScalarField(id.c_str(), colors[a], value[a], !same[a], speed, fieldW);
                applyAxis(a, r, get, set);
            }
        };

        auto getT = [](Component::TransformComponent& tf, int a) { return tf.translation[a]; };
        auto setT = [](Component::TransformComponent& tf, int a, float v) { tf.translation[a] = v; };
        auto getS = [](Component::TransformComponent& tf, int a) { return tf.scale[a]; };
        auto setS = [](Component::TransformComponent& tf, int a, float v) { tf.scale[a] = v; };
        auto getR = [](Component::TransformComponent& tf, int a) { return Core::Math::EulerDegrees(tf.rotation)[a]; };
        auto setR = [](Component::TransformComponent& tf, int a, float v) {
            glm::vec3 e = Core::Math::EulerDegrees(tf.rotation);
            e[a] = v;
            tf.rotation = glm::quat(glm::radians(e));
        };

        drawRow("Translation", "mt_t", firstTrans, sameTrans, 0.1f, getT, setT);
        drawRow("Rotation", "mt_r", firstEuler, glm::bvec3(allSameRot), 0.5f, getR, setR);
        drawRow("Scale", "mt_s", firstScale, glm::bvec3(allSameScale), 0.01f, getS, setS);
    }
}

void EditorUpdate(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    SyncOpenAssets(ctx, state, registry);

    if (state->editor.bAutoSave && ctx->bGameLoaded && !state->editor.modifiedScenes.IsEmpty()) {
        state->editor.autoSaveTimer += state->timeFrame->deltaTime;
        if (state->editor.autoSaveTimer >= state->editor.autoSaveInterval) {
            state->editor.autoSaveTimer = 0.0f;
            SaveModifiedScenes(ctx, state, registry);
        }
    }

    if (IsPlaying(state)) {
        const bool popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        if (!popupOpen && state->input.GetActionState(Actions::ACTION_ESCAPE).pressed) {
            if (state->inputContext == Engine::InputContext::Gameplay) {
                state->inputContext = Engine::InputContext::Menu;
                ctx->setCursorHiddenFn(false);

                // Snap the editor camera to the game camera
                auto gameCamView = registry.View<Component::GameCameraTag, Component::TransformComponent>();
                auto editorCamView = registry.View<Component::EditorCameraTag, Engine::Mut<Component::TransformComponent>>();
                if (gameCamView.front() != entt::null && editorCamView.front() != entt::null) {
                    const auto& gameT = gameCamView.get<Component::TransformComponent>(gameCamView.front());
                    auto& editorT = editorCamView.get<Component::TransformComponent>(editorCamView.front());
                    editorT.translation = gameT.translation;
                    editorT.rotation = gameT.rotation;
                }
            }
            else if (state->inputContext == Engine::InputContext::Menu) {
                PlayStop(ctx, state, registry);
            }
        }
    }
}

void EditorTickInput(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (!ctx->bImguiMouseCaptured && !state->editor.bExclusiveGizmoActivePrev && state->input.GetActionState(Actions::ACTION_VIEWPORT_SELECT).pressed) {
        state->requests.bViewportClickPending = true;
    }
    HandleEditorHotkeys(ctx, state, registry);
}

void DrawEditorInterface(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ZoneScoped;
    {
        ZoneScopedN("TexResidencyTick");
        state->editor.texResidency.Tick(ctx, state, registry);
    }
    state->editor.ResetFrameCache();
    state->editor.bExclusiveGizmoActivePrev = state->editor.bExclusiveGizmoActive;
    state->editor.bExclusiveGizmoActive = false;
    {
        ZoneScopedN("UndoTick");
        state->editor.undo.Tick(ctx, state, registry, ImGui::IsAnyItemActive() || ImGuizmo::IsUsingAny() || state->editor.activeDotHandleId >= 0);
    }

    bool bJustSelected = false;
    {
        ZoneScopedN("HandleViewportSelection");
        bJustSelected = HandleViewportSelection(ctx, state, registry);
    }
    {
        ZoneScopedN("SyncActiveScene");
        SyncActiveScene(ctx, state, registry);
    }

    {
        ZoneScopedN("DrawDebugViewWindow");
        DrawDebugViewWindow(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawDiagnosticsWindow");
        DrawDiagnosticsWindow(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawProjectConfigWindow");
        DrawProjectConfigWindow(ctx, state);
    }
    {
        ZoneScopedN("DrawLightingWindow");
        DrawLightingWindow(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawInputBindingsWindow");
        DrawInputBindingsWindow(ctx, state);
    }
    {
        ZoneScopedN("DrawPhysicsLayersWindow");
        DrawPhysicsLayersWindow(state, registry);
    }
    {
        ZoneScopedN("DrawGameplayWindow");
        DrawGameplayWindow(ctx, state, registry);
    }

    ImGuizmo::SetOrthographic(false);
    ImGuizmo::BeginFrame();
    ImGuizmo::SetDrawlist(ImGui::GetBackgroundDrawList());
    ImGuizmo::SetRect(
        static_cast<float>(ctx->windowContext.viewportOffsetX),
        static_cast<float>(ctx->windowContext.viewportOffsetY),
        static_cast<float>(ctx->windowContext.viewportWidth),
        static_cast<float>(ctx->windowContext.viewportHeight)
    );

    {
        ZoneScopedN("DrawViewManipulatorAndOverlay");
        DrawViewManipulatorAndOverlay(ctx, state, registry);
    }

    const glm::mat4 view = registry.FrameMut<Render::RenderView>().currentViewData.view;
    const glm::mat4 proj = registry.FrameMut<Render::RenderView>().currentViewData.proj;

    {
        ZoneScopedN("DrawToolbar");
        DrawToolbar(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawScenesPanel");
        DrawScenesPanel(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawOutliner");
        DrawOutliner(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawSpawnPanel");
        DrawSpawnPanel(ctx, state, registry);
    }

    glm::vec3 multiGizmoCentroid{0.0f};
    int transformCount = 0;
    for (auto entity : state->editor.selectedEntities) {
        if (registry.Has<Component::TransformComponent>(entity)) {
            multiGizmoCentroid += Component::ComputeWorldTransform(registry, entity).translation;
            ++transformCount;
        }
    }
    if (transformCount > 0) {
        multiGizmoCentroid /= static_cast<float>(transformCount);
    }

    {
        ZoneScopedN("DrawDetailsPanel");
        DrawDetailsPanel(ctx, state, registry, multiGizmoCentroid, transformCount);
    }
    {
        ZoneScopedN("DrawSelectionGizmos");
        DrawSelectionGizmos(ctx, state, registry, view, proj, multiGizmoCentroid, bJustSelected);
    }

    {
        ZoneScopedN("DrawPostProcessingWindow");
        DrawPostProcessingWindow(state, registry);
    }
    {
        ZoneScopedN("DrawSceneStatsWindow");
        DrawSceneStatsWindow(state, registry);
    }
    {
        ZoneScopedN("DrawPerformanceWindow");
        DrawPerformanceWindow(ctx, state);
    }
    {
        ZoneScopedN("DrawUndoHistoryWindow");
        DrawUndoHistoryWindow(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawMaterialsWindow");
        DrawMaterialsWindow(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawTexturesWindow");
        DrawTexturesWindow(ctx, state, registry);
    }
    {
        ZoneScopedN("DrawToasts");
        DrawToasts(ctx, state, registry);
    }
}

static bool HandleViewportSelection(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    bool bJustSelected = false;

    const bool ctrlHeld = state->input.GetActionState(Actions::ACTION_MODIFIER_CTRL).down;
    if (state->requests.bViewportClickPending) {
        state->requests.bViewportClickPending = false;

        if (state->inputContext != Engine::InputContext::Gameplay && !ctx->bImguiMouseCaptured && !state->editor.bExclusiveGizmoActivePrev) {
            const entt::entity clicked = FindEntity(state, StringID{ctx->lastKnownStableIdUnderCursor}, registry);
            if (clicked != entt::null) {
                bJustSelected = true;
                state->editor.selectedFolders.Clear();
                if (ctrlHeld) {
                    auto pos = std::find(state->editor.selectedEntities.begin(), state->editor.selectedEntities.end(), clicked);
                    if (pos != state->editor.selectedEntities.end()) {
                        state->editor.selectedEntities.Remove(pos);
                    }
                    else {
                        state->editor.selectedEntities.PushBack(clicked);
                    }
                }
                else {
                    state->editor.selectedEntities.Clear();
                    state->editor.selectedEntities.PushBack(clicked);
                }
            }
            else if (!ctrlHeld) {
                state->editor.selectedFolders.Clear();
                state->editor.selectedEntities.Clear();
            }
        }
    }

    return bJustSelected;
}

static void ToggleDebugView(Engine::EngineState* state, const DebugHotkey& hotkey)
{
    if (state->debug.resourceName == hotkey.resourceName && state->debug.viewAspect == hotkey.aspect && state->debug.transformationType == hotkey.transform) {
        state->debug.resourceName.Clear();
    }
    else {
        state->debug.SetView(hotkey.resourceName, hotkey.transform, hotkey.aspect);
    }
}

static void HandleEditorHotkeys(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    const bool ctrlHeld = state->input.GetActionState(Actions::ACTION_MODIFIER_CTRL).down;

    if (state->inputContext == Engine::InputContext::Editor && !ctx->bImGuiWantsTextInput) {
        const bool popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        const bool rmbHeld = state->input.GetActionState(Actions::ACTION_EDITOR_CAM_LOOK_MODIFIER).down;
        const bool multiSelectActive = state->editor.selectedEntities.Size() > 1;

        if (multiSelectActive && state->editor.currentGizmoOperation == ImGuizmo::SCALE) {
            state->editor.currentGizmoOperation = ImGuizmo::TRANSLATE;
        }
        if (!ctrlHeld) {
            if (state->input.GetActionState(Actions::ACTION_GIZMO_TRANSLATE).pressed) {
                state->editor.currentGizmoOperation = ImGuizmo::TRANSLATE;
            }
            else if (state->input.GetActionState(Actions::ACTION_GIZMO_ROTATE).pressed) {
                state->editor.currentGizmoOperation = ImGuizmo::ROTATE;
            }
            else if (state->input.GetActionState(Actions::ACTION_GIZMO_SCALE).pressed && !multiSelectActive) {
                state->editor.currentGizmoOperation = ImGuizmo::SCALE;
            }
        }

        if (!rmbHeld) {
            if (!popupOpen && ctrlHeld && state->input.GetActionState(Actions::ACTION_DUPLICATE).pressed) {
                DuplicateEntities(ctx, state, registry, state->editor.selectedEntities);
            }

            if (!popupOpen && ctrlHeld && !ImGui::IsAnyItemActive()) {
                const bool shiftHeld = state->input.GetActionState(Actions::ACTION_MODIFIER_SHIFT).down;
                if (state->input.GetActionState(Actions::ACTION_UNDO).pressed) {
                    if (shiftHeld) { state->editor.undo.Redo(ctx, state, registry); }
                    else { state->editor.undo.Undo(ctx, state, registry); }
                }
                else if (state->input.GetActionState(Actions::ACTION_REDO).pressed) {
                    state->editor.undo.Redo(ctx, state, registry);
                }
                else if (state->input.GetActionState(Actions::ACTION_SAVE).pressed) {
                    if (shiftHeld) { SaveModifiedScenes(ctx, state, registry); }
                    else { SaveEditorScene(ctx, state, registry, state->scene.currentSceneId); }
                }
                else if (state->input.GetActionState(Actions::ACTION_COPY).pressed) {
                    CopyEntitiesToClipboard(ctx, state, registry, state->editor.selectedEntities);
                }
                else if (state->input.GetActionState(Actions::ACTION_PASTE).pressed) {
                    PasteEntitiesFromClipboard(ctx, state, registry);
                }
            }

            if (!popupOpen && !state->editor.bMaterialListFocused && state->input.GetActionState(Actions::ACTION_DELETE_SELECTED).pressed) {
                DeleteSelectedEntities(ctx, state, registry);
            }

            if (!popupOpen && !state->editor.bExclusiveGizmoActivePrev && state->input.GetActionState(Actions::ACTION_ESCAPE).pressed) {
                state->editor.selectedFolders.Clear();
                state->editor.selectedEntities.Clear();
            }

            if (!popupOpen && state->input.GetActionState(Actions::ACTION_BEGIN_RENAME).pressed) {
                if (state->editor.bMaterialListFocused) {
                    if (const Assets::Material* mat = registry.Service<Engine::MaterialManager>().GetMaterial(state->editor.selectedMaterial)) {
                        state->editor.renamingMaterial = state->editor.selectedMaterial;
                        state->editor.bMaterialRenameRequestFocus = true;
                        strncpy_s(state->editor.materialRenameBuffer, mat->name.c_str(), sizeof(state->editor.materialRenameBuffer) - 1);
                    }
                    else if (const Assets::TextMaterial* textMat = registry.Service<Engine::MaterialManager>().GetTextMaterial(state->editor.selectedTextMaterial)) {
                        state->editor.renamingTextMaterial = state->editor.selectedTextMaterial;
                        state->editor.bMaterialRenameRequestFocus = true;
                        strncpy_s(state->editor.materialRenameBuffer, textMat->name.c_str(), sizeof(state->editor.materialRenameBuffer) - 1);
                    }
                }
                else if (state->editor.selectedFolders.Size() == 1 && registry.Valid(state->editor.selectedFolders[0])) {
                    if (const auto* fc = registry.TryGet<Component::SceneFolderComponent>(state->editor.selectedFolders[0])) {
                        state->editor.renamingEntity = state->editor.selectedFolders[0];
                        state->editor.renameRequestFocus = true;
                        strncpy_s(state->editor.renameBuffer, fc->name.c_str(), sizeof(state->editor.renameBuffer) - 1);
                    }
                }
                else if (state->editor.selectedEntities.Size() == 1) {
                    entt::entity target = state->editor.selectedEntities[0];
                    if (registry.Valid(target)) {
                        state->editor.renamingEntity = target;
                        state->editor.renameRequestFocus = true;
                        const auto* nc = registry.TryGet<Component::NameComponent>(target);
                        strncpy_s(state->editor.renameBuffer, nc ? nc->name.c_str() : "", sizeof(state->editor.renameBuffer) - 1);
                    }
                }
            }

            if (!popupOpen && state->input.GetActionState(Actions::ACTION_FOCUS_SELECTION).pressed && !state->editor.selectedEntities.IsEmpty()) {
                entt::entity target = state->editor.selectedEntities.Front();
                if (registry.Valid(target)) {
                    auto* targetTransform = registry.TryGet<Component::TransformComponent>(target);

                    auto editorCamView = registry.View<Component::EditorCameraTag, Component::FreeCameraComponent, Engine::Mut<Component::TransformComponent>>();
                    for (entt::entity camEntity : editorCamView) {
                        auto& camTransform = editorCamView.get<Component::TransformComponent>(camEntity);
                        const glm::vec3 camForward = glm::normalize(camTransform.rotation * WORLD_FORWARD);

                        glm::vec3 focusPoint = targetTransform ? Component::ComputeWorldTransform(registry, target).translation : glm::vec3(0.0f);
                        float focusDist = 1.0f;

                        Assets::StaticModelHandle modelHandle = Assets::StaticModelHandle::INVALID;
                        if (const auto* rt = registry.TryGet<Component::MeshRuntime>(target)) {
                            modelHandle = rt->modelHandle;
                        }

                        if (modelHandle.IsValid()) {
                            if (const Assets::StaticModel* model = registry.Assets().GetModel(modelHandle)) {
                                if (model->modelLoadState == Assets::StaticModel::ModelLoadState::Loaded) {
                                    AABB aabb = model->bounds.aabb;
                                    // Single primitive instead of whole model
                                    if (const auto* prim = registry.TryGet<Component::StaticMeshPrimitiveComponent>(target)) {
                                        uint32_t ordinal = 0;
                                        const auto& nodes = model->modelData.nodes;
                                        const auto& meshes = model->modelData.meshes;
                                        for (uint32_t n = 0; n < nodes.Size(); ++n) {
                                            const uint32_t mi = nodes[n].meshIndex;
                                            if (mi == ~0u || mi >= meshes.Size()) { continue; }
                                            const auto& props = meshes[mi].primitiveProperties;
                                            if (prim->primitiveOrdinal >= ordinal && prim->primitiveOrdinal < ordinal + props.Size()) {
                                                const Assets::PrimitiveProperty& p = props[prim->primitiveOrdinal - ordinal];
                                                aabb = AABB{p.boundingBoxMin, p.boundingBoxMax};
                                                break;
                                            }
                                            ordinal += static_cast<uint32_t>(props.Size());
                                        }
                                    }
                                    const glm::vec3 localCenter = aabb.Center();
                                    const glm::vec3 localHalf = aabb.HalfExtents();

                                    if (targetTransform) {
                                        const Transform world = Component::ComputeWorldTransform(registry, target);
                                        const glm::mat4 worldMatrix = world.GetMatrix();
                                        focusPoint = glm::vec3(worldMatrix * glm::vec4(localCenter, 1.0f));
                                        const glm::vec3 scale = world.scale;
                                        const float maxScale = glm::max(glm::max(glm::abs(scale.x), glm::abs(scale.y)), glm::abs(scale.z));
                                        focusDist = glm::length(localHalf) * maxScale + 2.0f;
                                    }
                                }
                            }
                        }

                        camTransform.translation = focusPoint - camForward * focusDist;
                        break;
                    }
                }
            }
        }

        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_1).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[0]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_2).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[1]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_3).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[2]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_4).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[3]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_5).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[4]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_6).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[5]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_7).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[6]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_8).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[7]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_9).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[8]); }
        if (state->input.GetActionState(Actions::ACTION_DEBUG_VIEW_0).pressed) { ToggleDebugView(state, DEBUG_HOTKEYS[9]); }
    }
}

static void DrawScreenFadeConfig(Render::ScreenFadeState& fade)
{
    const char* modes[] = {"None", "Fade", "Iris", "Wipe", "Dissolve", "Letterbox"};
    int currentMode = static_cast<int>(fade.mode);
    if (ImGui::Combo("Fade Mode", &currentMode, modes, IM_ARRAYSIZE(modes))) {
        fade.mode = static_cast<Render::ScreenFadeMode>(currentMode);
    }
    if (fade.mode == Render::ScreenFadeMode::None) { return; }

    Engine::Widgets::SliderFloat("Progress", &fade.progress, 0.0f, 1.0f, {.reset = true, .resetTo = 0.0f});
    Engine::Widgets::SliderFloat("Softness", &fade.softness, 0.0f, 0.5f, {.reset = true, .resetTo = 0.03f});
    ImGui::ColorEdit3("Fade Color", &fade.color.x);
    ImGui::Checkbox("Draw Over UI", &fade.bDrawOverUI);
    if (fade.mode == Render::ScreenFadeMode::Iris || fade.mode == Render::ScreenFadeMode::Dissolve) {
        ImGui::DragFloat2("Center", &fade.center.x, 0.01f, -1.0f, 2.0f);
    }
    if (fade.mode == Render::ScreenFadeMode::Wipe) {
        ImGui::DragFloat2("Direction", &fade.direction.x, 0.01f, -1.0f, 1.0f);
    }
}

static void DrawGameplayWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_GAMEPLAY];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_GAMEPLAY].title, &bOpen)) {
        if (IsPlaying(state)) {
            ImGui::Text("Checkpoint ID:       %llu", state->scene.currentCheckpointId.id);
            ImGui::Text("Checkpoint Priority: %d", state->scene.currentCheckpointPriority);
        }
        else {
            ImGui::TextDisabled("Not playing");
        }

        ctx->gameApi->gameDrawGameplayWindow(ctx, state, registry);

        ImGui::SeparatorText("Screen Fade");
        DrawScreenFadeConfig(state->screenFade);
    }
    ImGui::End();
}

static void DrawViewManipulatorAndOverlay(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    const Render::FrameBuffer& frameBuffer = registry.Frame<Render::FrameBuffer>();
    auto editorCameraView = registry.View<Component::FreeCameraComponent, Engine::Mut<Component::TransformComponent>, Component::EditorCameraTag>();
    assert(editorCameraView.size_hint() > 0);
    auto& editorCameraTransform = editorCameraView.get<Component::TransformComponent>(editorCameraView.front());

    // View Manipulator Gizmo
    {
        const float gizmoSize = 128.0f;
        const auto vpRight = static_cast<float>(ctx->windowContext.viewportOffsetX + ctx->windowContext.viewportWidth);
        const auto vpTop = static_cast<float>(ctx->windowContext.viewportOffsetY);

        // Determine orbit pivot: selected object's world pos, or 8 units ahead of camera
        glm::vec3 orbitPivot = editorCameraTransform.translation + registry.FrameMut<Render::RenderView>().currentViewData.cameraForward * 8.0f;
        float orbitDist = 8.0f;
        bool orbitAroundObject = false;

        if (!state->editor.selectedEntities.IsEmpty()) {
            entt::entity target = state->editor.selectedEntities.Front();
            if (registry.Valid(target)) {
                if (const auto* targetTransform = registry.TryGet<Component::TransformComponent>(target)) {
                    orbitPivot = targetTransform->translation;
                    orbitDist = glm::max(glm::length(orbitPivot - editorCameraTransform.translation), 0.1f);
                    orbitAroundObject = true;
                }
            }
        }

        glm::mat4 viewCopy = registry.FrameMut<Render::RenderView>().currentViewData.view;
        ImGuizmo::ViewManipulate(glm::value_ptr(viewCopy), orbitDist, ImVec2(vpRight - gizmoSize, vpTop), ImVec2(gizmoSize, gizmoSize), 0x10101080);

        if (viewCopy != registry.FrameMut<Render::RenderView>().currentViewData.view) {
            const glm::mat4 invView = glm::inverse(viewCopy);
            const glm::vec3 newForward = -glm::normalize(glm::vec3(invView[2]));
            const glm::vec3 newUp = glm::normalize(glm::vec3(invView[1]));

            editorCameraTransform.rotation = glm::normalize(glm::quat_cast(glm::mat3(invView)));

            if (orbitAroundObject) {
                editorCameraTransform.translation = orbitPivot - newForward * orbitDist;
            }

            registry.FrameMut<Render::RenderView>().currentViewData.cameraForward = newForward;
            registry.FrameMut<Render::RenderView>().currentViewData.cameraLookAt = editorCameraTransform.translation + newForward;
            registry.FrameMut<Render::RenderView>().currentViewData.view = glm::lookAt(editorCameraTransform.translation, editorCameraTransform.translation + newForward, newUp);
        }

        constexpr ImGuiWindowFlags fpsFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                              ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize;
        const auto vpLeft = static_cast<float>(ctx->windowContext.viewportOffsetX);
        ImGui::SetNextWindowPos(ImVec2(vpLeft + 8.0f, vpTop + 8.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.5f);
        if (ImGui::Begin("##fps_overlay", nullptr, fpsFlags)) {
            const float wallMs = frameBuffer.timeFrame.renderWallMs;
            ImGui::Text("%.0f FPS (%.2f ms) | GPU %.2f ms | Limited by %s", wallMs > 0.0f ? 1000.0f / wallMs : 0.0f, wallMs, frameBuffer.timeFrame.gpuFrameMs, Core::FrameLimiter(frameBuffer.timeFrame));
        }
        ImGui::End();
    }
}

static void DrawToasts(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    CollectToasts(ctx);
    auto& active = ctx->toasts.active;
    if (active.IsEmpty()) { return; }

    constexpr float WIDTH = 400.0f;
    constexpr float MARGIN = 16.0f;
    constexpr float GAP = 8.0f;
    constexpr float FADE_SECONDS = 0.5f;
    constexpr float BAR_HEIGHT = 4.0f;
    constexpr float STRIP_WIDTH = 5.0f;
    constexpr float FONT_SCALE = 1.0f;
    const ImVec4 background(0.09f, 0.09f, 0.10f, 1.0f);
    const ImVec4 textColor(0.94f, 0.94f, 0.94f, 1.0f);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float dt = ImGui::GetIO().DeltaTime;
    const float right = viewport->WorkPos.x + viewport->WorkSize.x - MARGIN;
    float bottom = viewport->WorkPos.y + viewport->WorkSize.y - MARGIN;
    const ImVec2 framePadding = ImGui::GetStyle().FramePadding;
    const float fontSize = ImGui::GetStyle().FontSizeBase * FONT_SCALE;

    for (size_t i = active.Size(); i-- > 0;) {
        ActiveToast& toast = active[i];
        const bool bTimed = toast.desc.seconds > 0.0f;
        const float remaining = toast.desc.seconds - toast.age;
        const ImVec4 accent = toast.desc.level == ToastLevel::Error ? ImVec4(0.9f, 0.3f, 0.3f, 1.0f) : toast.desc.level == ToastLevel::Warn ? ImVec4(0.95f, 0.75f, 0.3f, 1.0f) : ImVec4(0.45f, 0.7f, 0.95f, 1.0f);

        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::SetNextWindowPos(ImVec2(right, bottom), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(WIDTH, 0.0f), ImVec2(WIDTH, 1e6f));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, bTimed ? glm::clamp(remaining / FADE_SECONDS, 0.0f, 1.0f) : 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f + STRIP_WIDTH, 12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, accent);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, background);
        ImGui::PushStyleColor(ImGuiCol_Text, textColor);
        ImGui::PushFont(nullptr, fontSize);
        bool bDismiss = false;
        if (ImGui::Begin(Core::InlineString<32>::Format("##toast_%u", toast.id).c_str(), nullptr, flags)) {
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            const ImVec2 pos = ImGui::GetWindowPos();
            const ImVec2 size = ImGui::GetWindowSize();
            ImGui::GetWindowDrawList()->AddRectFilled(pos, ImVec2(pos.x + STRIP_WIDTH, pos.y + size.y), ImGui::GetColorU32(accent));

            ImGui::TextColored(accent, "%s", toast.desc.level == ToastLevel::Error ? "Error" : toast.desc.level == ToastLevel::Warn ? "Warning" : "Info");
            ImGui::PushTextWrapPos(WIDTH - 28.0f);
            ImGui::TextUnformatted(toast.desc.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(0.0f, 8.0f));

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(framePadding.x * 1.5f, framePadding.y * 1.5f));
            if (toast.desc.action && ImGui::Button(toast.desc.actionLabel.IsEmpty() ? "OK" : toast.desc.actionLabel.c_str())) {
                toast.desc.action(ctx, state, registry);
                bDismiss = true;
            }
            if (toast.desc.action) { ImGui::SameLine(); }
            bDismiss |= ImGui::Button("Dismiss");
            ImGui::PopStyleVar();

            if (bTimed) {
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("closes in %.0fs", glm::max(glm::ceil(remaining), 1.0f));
                const float fraction = glm::clamp(remaining / toast.desc.seconds, 0.0f, 1.0f);
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(pos.x, pos.y + size.y - BAR_HEIGHT), ImVec2(pos.x + size.x * fraction, pos.y + size.y), ImGui::GetColorU32(accent));
                if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) { toast.age += dt; }
            }
            bottom -= ImGui::GetWindowHeight() + GAP;
        }
        ImGui::End();
        ImGui::PopFont();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);
        if (bDismiss || (bTimed && toast.age >= toast.desc.seconds)) { active.RemoveAt(i); }
    }
}

static constexpr int MAX_RECORD_SLOTS = 9;

static void DrawSceneSlots(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const ImVec4& occupiedColor, const ImVec2& buttonSize);

static Core::InlineString<16> RecordSlotName(int slot)
{
    return Core::InlineString<16>::Format("rec_%d", slot + 1);
}

static const Engine::IAssetLoader::CachedPlayMetadata* FindRecording(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, int slot)
{
    const Core::InlineString<16> name = RecordSlotName(slot);
    for (const auto& [id, meta] : registry.Assets().GetPlayCache()) {
        if (meta.name == name.c_str() && meta.sceneId == state->scene.currentSceneId) {
            return &meta;
        }
    }
    return nullptr;
}

static void DrawRecordSlots(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const ImVec4& occupiedColor, const ImVec2& buttonSize)
{
    const ImVec4 recordingColor(0.75f, 0.15f, 0.15f, 1.0f);
    Engine::CameraRecorder& recorder = state->cameraRecorder;
    const bool bRunBusy = state->playtest.bActive || !state->playtest.pendingPath.IsEmpty();
    for (int i = 0; i < MAX_RECORD_SLOTS; ++i) {
        const Core::InlineString<16> name = RecordSlotName(i);
        const Engine::IAssetLoader::CachedPlayMetadata* meta = FindRecording(ctx, state, registry, i);
        const bool bRecordingThis = recorder.bActive && recorder.name == name.c_str();
        ImGui::SameLine();
        ImGui::PushID(2000 + i);
        if (bRecordingThis) {
            ImGui::PushStyleColor(ImGuiCol_Button, recordingColor);
        }
        else if (meta != nullptr) {
            ImGui::PushStyleColor(ImGuiCol_Button, occupiedColor);
        }
        if (ImGui::Button(Core::InlineString<8>::Format("%d", i + 1).c_str(), buttonSize)) {
            if (bRecordingThis) {
                recorder.Stop(ctx, state, registry);
            }
            else if (ImGui::GetIO().KeyShift) {
                recorder.Start(ctx, state, name.c_str());
            }
            else if (meta != nullptr && !bRunBusy && !recorder.bActive) {
                state->playtest.Arm(meta->source.c_str());
            }
        }
        if (bRecordingThis || meta != nullptr) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered()) {
            if (bRecordingThis) {
                ImGui::SetTooltip("Recording %s, %d frames\nClick or Escape to stop", name.c_str(), static_cast<int32_t>(recorder.samples.Size()));
            }
            else if (meta != nullptr) {
                ImGui::SetTooltip("%s.wplay, %u events\nClick to replay, shift-click to re-record", name.c_str(), meta->eventCount);
            }
            else {
                ImGui::SetTooltip("Slot %d: empty\nShift-click to record the camera, Escape to stop", i + 1);
            }
        }
        ImGui::PopID();
    }
}

static void DrawBookmarks(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    const ImVec4 occupiedColor(0.20f, 0.45f, 0.25f, 1.0f);
    const ImVec2 buttonSize(22.0f, 0.0f);

    static const char* const MODE_LABELS[] = {"Cam", "Scene", "Rec"};
    ImGui::SetNextItemWidth(64.0f);
    ImGui::Combo("##bookmark_mode", &state->editor.bookmarkMode, MODE_LABELS, static_cast<int>(std::size(MODE_LABELS)));
    if (state->editor.bookmarkMode == 2) {
        DrawRecordSlots(ctx, state, registry, occupiedColor, buttonSize);
        return;
    }
    if (state->editor.bookmarkMode == 1) {
        DrawSceneSlots(ctx, state, registry, occupiedColor, buttonSize);
        return;
    }

    auto editorCamView = registry.View<Component::TransformComponent, Component::EditorCameraTag>();
    const entt::entity editorCam = editorCamView.front();
    for (int i = 0; i < Engine::MAX_CAMERA_PRESETS; ++i) {
        Engine::CameraPreset& preset = state->projectConfig.cameraPresets[i];
        ImGui::SameLine();
        ImGui::PushID(i);
        const bool bOccupied = preset.bSet;
        if (bOccupied) {
            ImGui::PushStyleColor(ImGuiCol_Button, occupiedColor);
        }
        if (ImGui::Button(Core::InlineString<8>::Format("%d", i + 1).c_str(), buttonSize) && editorCam != entt::null) {
            auto& tf = registry.GetMut<Component::TransformComponent>(editorCam);
            if (ImGui::GetIO().KeyShift) {
                preset.translation = tf.translation;
                preset.rotation = tf.rotation;
                preset.bSet = true;
                Engine::WriteProjectConfig(state->projectConfig, state->allocator);
            }
            else if (preset.bSet) {
                tf.translation = preset.translation;
                tf.rotation = preset.rotation;
                state->requests.RequestRenderReset(Render::RenderReset::Cut);
            }
        }
        if (bOccupied) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Editor camera bookmark %d. Shift-click to save the current view; click to jump to it. Green = occupied.", i + 1);
        }
        ImGui::PopID();
    }
}

static void DrawSceneSlots(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const ImVec4& occupiedColor, const ImVec2& buttonSize)
{
    for (int i = 0; i < Engine::MAX_SCENE_SLOTS; ++i) {
        Engine::SceneSlot& slot = state->projectConfig.sceneSlots[i];
        ImGui::SameLine();
        ImGui::PushID(1000 + i);
        const bool bOccupied = static_cast<bool>(slot.sceneId);
        if (bOccupied) {
            ImGui::PushStyleColor(ImGuiCol_Button, occupiedColor);
        }
        if (ImGui::Button(Core::InlineString<8>::Format("%d", i + 1).c_str(), buttonSize)) {
            if (ImGui::GetIO().KeyShift) {
                SaveSceneSlot(state, i);
            }
            else {
                LoadSceneSlot(ctx, state, registry, i);
            }
        }
        if (bOccupied) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered()) {
            if (bOccupied) {
                const auto* meta = registry.Assets().GetSceneCache().Find(slot.sceneId);
                ImGui::SetTooltip("Numpad %d: '%s'\nClick or press Numpad %d to unload everything and load it.\nShift-click or Ctrl+Numpad %d to rebind to the current scene.", i + 1,
                                  meta ? meta->sceneName.c_str() : "(missing)", i + 1, i + 1);
            }
            else {
                ImGui::SetTooltip("Numpad %d: empty.\nShift-click or Ctrl+Numpad %d to bind the current scene.", i + 1, i + 1);
            }
        }
        ImGui::PopID();
    }
}

static void DrawToolbar(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    const bool multiSelected = state->editor.selectedEntities.Size() > 1;
    if (multiSelected) {
        state->editor.currentGizmoMode = ImGuizmo::WORLD;
    }

    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_TOOLBAR];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_TOOLBAR].title, &bOpen, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (ImGui::RadioButton("T##gizmo_op", state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE)) { state->editor.currentGizmoOperation = ImGuizmo::TRANSLATE; }
        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Translate (W)"); }
        ImGui::SameLine();
        if (ImGui::RadioButton("R##gizmo_op", state->editor.currentGizmoOperation == ImGuizmo::ROTATE)) { state->editor.currentGizmoOperation = ImGuizmo::ROTATE; }
        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Rotate (E)"); }
        ImGui::SameLine();
        ImGui::BeginDisabled(multiSelected);
        if (ImGui::RadioButton("S##gizmo_op", state->editor.currentGizmoOperation == ImGuizmo::SCALE)) { state->editor.currentGizmoOperation = ImGuizmo::SCALE; }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(multiSelected ? "Scale (R) — unavailable for multi-selection" : "Scale (R)");
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();

        ImGui::BeginDisabled(state->editor.currentGizmoOperation == ImGuizmo::SCALE || multiSelected);
        if (ImGui::RadioButton("L##gizmo_mode", state->editor.currentGizmoMode == ImGuizmo::LOCAL)) { state->editor.currentGizmoMode = ImGuizmo::LOCAL; }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("Local space"); }
        ImGui::SameLine();
        if (ImGui::RadioButton("W##gizmo_mode", state->editor.currentGizmoMode == ImGuizmo::WORLD)) { state->editor.currentGizmoMode = ImGuizmo::WORLD; }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { ImGui::SetTooltip("World space"); }
        ImGui::EndDisabled();

        if (state->editor.currentGizmoOperation == ImGuizmo::SCALE) {
            ImGui::SameLine();
            ImGui::Checkbox("Uni##gizmo_uni", &state->editor.bUniformScaleMode);
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Uniform scale"); }
        }

        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();

        ImGui::Checkbox("Snap##gizmo_snap", &state->editor.bSnapEnabled);
        if (state->editor.bSnapEnabled) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(55.0f);
            if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE) {
                ImGui::DragFloat("##snap_val", &state->editor.snapTranslation, 0.05f, 0.01f, 10.0f, "%.2f");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Translation snap (world units)");
            }
            else if (state->editor.currentGizmoOperation == ImGuizmo::ROTATE) {
                ImGui::DragFloat("##snap_val", &state->editor.snapRotation, 1.0f, 1.0f, 180.0f, "%.0f deg");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rotation snap (degrees)");
            }
            else {
                ImGui::DragFloat("##snap_val", &state->editor.snapScale, 0.05f, 0.01f, 2.0f, "%.2f");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Scale snap");
            }
            if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE) {
                ImGui::SameLine();
                // todo remove, just infer from local/world space
                ImGui::Checkbox("World Grid##snap_world_grid", &state->editor.bSnapWorldGrid);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Snap to world-origin-aligned grid rather than drag-relative increments");
            }
        }

        if (state->editor.prevSelectedEntities != state->editor.selectedEntities) {
            ImGui::ClearActiveID();
            if (state->editor.selectedEntities.Size() == 1) {
                if (auto* tf = registry.TryGet<Component::TransformComponent>(state->editor.selectedEntities[0])) {
                    const bool scaleIsUniform = glm::epsilonEqual(tf->scale.x, tf->scale.y, POSITION_EPSILON) && glm::epsilonEqual(tf->scale.y, tf->scale.z, POSITION_EPSILON);
                    state->editor.bUniformScaleMode = scaleIsUniform;
                }
            }
        }
        state->editor.prevSelectedEntities = state->editor.selectedEntities;

        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();

        if (IsSimulating(state)) {
            const float runSeconds = state->timeFrame->totalTime - state->runStartTime;
            if (ImGui::Button("Stop Simulate")) {
                SimulateStop(ctx, state, registry);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%.0f s", runSeconds);
        }
        else if (IsPlaying(state)) {
            const float runSeconds = state->timeFrame->totalTime - state->runStartTime;
            if (ImGui::Button("Stop")) {
                PlayStop(ctx, state, registry);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%.0f s", runSeconds);
            if (state->inputContext == Engine::InputContext::Menu) {
                ImGui::SameLine();
                if (ImGui::Button("Enter Game")) {
                    state->inputContext = Engine::InputContext::Gameplay;
                    ctx->setCursorHiddenFn(true);
                    state->editor.selectedEntities.Clear();
                }
            }
        }
        else {
            bool bAnyRuntime = false;
            bool bAnyOutdated = false;
            for (const RuntimeSceneMetadata& scene : state->editor.loadedScenes) {
                const RuntimeSceneStatus& status = GetRuntimeSceneStatus(ctx, state, registry, scene.sceneId);
                bAnyRuntime |= status.bExists;
                bAnyOutdated |= status.bExists && status.IsOutdated();
            }
            const bool bUseRuntimeScenes = state->projectConfig.bUseRuntimeScenes && bAnyRuntime;

            ImGui::BeginDisabled(!ctx->bGameLoaded);
            if (ImGui::Button("Play")) {
                state->editor.stuckBodyCount = FindStaticBodiesUnderMovers(state, state->editor.stuckBodies, registry);
                if (state->editor.stuckBodyCount == 0) { PlayStart(ctx, state, registry, bUseRuntimeScenes); }
                else { ImGui::OpenPopup("Hierarchy Problems"); }
            }
            ImGui::SameLine();
            if (ImGui::Button("Simulate")) {
                SimulateStart(ctx, state, registry, bUseRuntimeScenes);
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            ImGui::BeginDisabled(!bAnyRuntime);
            if (bAnyOutdated) { ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.6f, 0.2f, 1.0f)); }
            if (ImGui::Checkbox("Runtime", &state->projectConfig.bUseRuntimeScenes)) {
                WriteProjectConfig(state->projectConfig, state->allocator);
            }
            if (bAnyOutdated) { ImGui::PopStyleColor(); }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s", !bAnyRuntime ? "No loaded scene has saved runtime state"
                                        : bAnyOutdated ? "Start from saved runtime state\nOutdated; see the scene in Scenes"
                                        : "Start from saved runtime state");
            }
            if (ImGui::BeginPopupModal("Hierarchy Problems", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::Text("%u static bodies are children of kinematic or dynamic bodies.", state->editor.stuckBodyCount);
                ImGui::TextDisabled("They cannot follow their parent during play. Make them kinematic.");
                const uint32_t shown = std::min(state->editor.stuckBodyCount, static_cast<uint32_t>(std::size(state->editor.stuckBodies)));
                for (uint32_t i = 0; i < shown; ++i) {
                    if (!registry.Valid(state->editor.stuckBodies[i])) { continue; }
                    const auto* name = registry.TryGet<Component::NameComponent>(state->editor.stuckBodies[i]);
                    const auto label = Core::InlineString<160>::Format("%s##stuck%u", name ? name->name.c_str() : "Unnamed", i);
                    if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups)) {
                        state->editor.selectedFolders.Clear();
                        state->editor.selectedEntities.Clear();
                        state->editor.selectedEntities.PushBack(state->editor.stuckBodies[i]);
                    }
                }
                if (state->editor.stuckBodyCount > shown) { ImGui::TextDisabled("and %u more", state->editor.stuckBodyCount - shown); }
                if (ImGui::Button("Play Anyway")) {
                    ImGui::CloseCurrentPopup();
                    PlayStart(ctx, state, registry, bUseRuntimeScenes);
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) { ImGui::CloseCurrentPopup(); }
                ImGui::EndPopup();
            }
            if (!ctx->bGameLoaded) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "game.dll missing");
            }
        }

        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();
        DrawBookmarks(ctx, state, registry);

        // Right-aligned controls: sprite, debug draw and physics debug combos
        {
            struct FlagItem
            {
                const char* label;
                uint32_t bit;
            };
            static constexpr FlagItem OBJECT_TYPES[] = {
                {"Area Lights", Engine::EDITOR_OBJECT_AREA_LIGHT},
                {"Sphere Lights", Engine::EDITOR_OBJECT_SPHERE_LIGHT},
                {"Directional Lights", Engine::EDITOR_OBJECT_DIRECTIONAL_LIGHT},
                {"Reflection Probes", Engine::EDITOR_OBJECT_REFLECTION_PROBE},
                {"DDGI Volumes", Engine::EDITOR_OBJECT_DDGI_VOLUME},
                {"Post Process Volumes", Engine::EDITOR_OBJECT_POST_PROCESS_VOLUME},
                {"Fog Volumes", Engine::EDITOR_OBJECT_FOG_VOLUME},
            };
            static constexpr FlagItem PHYSICS_TYPES[] = {
                {"Sensors", Engine::PHYSICS_DEBUG_SENSORS},
                {"Tagged", Engine::PHYSICS_DEBUG_TAGGED},
                {"Selected", Engine::PHYSICS_DEBUG_SELECTED},
                {"All Bodies", Engine::PHYSICS_DEBUG_ALL_BODIES},
                {"Awake", Engine::PHYSICS_DEBUG_AWAKE},
            };
            static constexpr FlagItem PHYSICS_COLORS[] = {
                {"Per body##color", 0},
                {"Sleep##color", Engine::PHYSICS_DEBUG_SLEEP_COLOR},
                {"Motion type##color", Engine::PHYSICS_DEBUG_MOTION_TYPE_COLOR},
                {"Shape type##color", Engine::PHYSICS_DEBUG_SHAPE_TYPE_COLOR},
                {"Island##color", Engine::PHYSICS_DEBUG_ISLAND_COLOR},
            };
            static constexpr FlagItem PHYSICS_OPTIONS[] = {
                {"Hide shape", Engine::PHYSICS_DEBUG_HIDE_SHAPE},
                {"Bounds", Engine::PHYSICS_DEBUG_BOUNDS},
                {"Centre of mass", Engine::PHYSICS_DEBUG_CENTER_OF_MASS},
                {"World transform", Engine::PHYSICS_DEBUG_WORLD_TRANSFORM},
                {"Velocity", Engine::PHYSICS_DEBUG_VELOCITY},
                {"Mass and inertia", Engine::PHYSICS_DEBUG_MASS_INERTIA},
                {"Support function", Engine::PHYSICS_DEBUG_SUPPORT_FUNCTION},
                {"Supporting face", Engine::PHYSICS_DEBUG_SUPPORTING_FACE},
            };
            constexpr uint32_t physicsColorBits = Engine::PHYSICS_DEBUG_SLEEP_COLOR | Engine::PHYSICS_DEBUG_MOTION_TYPE_COLOR | Engine::PHYSICS_DEBUG_SHAPE_TYPE_COLOR | Engine::PHYSICS_DEBUG_ISLAND_COLOR;
            static constexpr const char* DEBUG_DRAW_MODES[] = {"None##mode", "Selected##mode", "All##mode"};
            constexpr uint32_t physicsAll = Engine::PHYSICS_DEBUG_BODY_SETS;

            Engine::ProjectConfig& config = state->projectConfig;
            bool bChanged = false;
            auto flagCheckboxes = [&bChanged](uint32_t& mask, uint32_t all, const auto& items) {
                if (ImGui::SmallButton("All")) {
                    mask = all;
                    bChanged = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("None")) {
                    mask = 0;
                    bChanged = true;
                }
                for (const FlagItem& item : items) {
                    bChanged |= ImGui::CheckboxFlags(item.label, &mask, item.bit);
                }
            };

            constexpr float comboW = 84.0f;
            constexpr float spacing = 4.0f;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - (3.0f * comboW + 2.0f * spacing));

            ImGui::SetNextItemWidth(comboW);
            const uint32_t spriteMask = config.editorSpriteMask;
            if (ImGui::BeginCombo("##sprites", spriteMask == Engine::EDITOR_OBJECT_ALL ? "Sprites" : spriteMask == 0 ? "No Sprites" : "Sprites*")) {
                flagCheckboxes(config.editorSpriteMask, Engine::EDITOR_OBJECT_ALL, OBJECT_TYPES);
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Viewport sprite icons per type"); }

            ImGui::SameLine(0.0f, spacing);
            ImGui::SetNextItemWidth(comboW);
            const bool bDebugAllTypes = config.editorDebugDrawMask == Engine::EDITOR_OBJECT_ALL;
            const char* debugPreview = config.editorDebugDrawMode == Engine::LightDebugDrawMode::None ? "No Gizmos"
                                       : config.editorDebugDrawMode == Engine::LightDebugDrawMode::All ? (bDebugAllTypes ? "Gizmos: All" : "Gizmos: All*")
                                       : (bDebugAllTypes ? "Gizmos: Sel" : "Gizmos: Sel*");
            if (ImGui::BeginCombo("##debug_draw", debugPreview)) {
                for (int32_t i = 0; i < IM_ARRAYSIZE(DEBUG_DRAW_MODES); ++i) {
                    if (ImGui::RadioButton(DEBUG_DRAW_MODES[i], static_cast<int32_t>(config.editorDebugDrawMode) == i)) {
                        config.editorDebugDrawMode = static_cast<Engine::LightDebugDrawMode>(i);
                        bChanged = true;
                    }
                    ImGui::SameLine();
                }
                ImGui::NewLine();
                ImGui::Separator();
                flagCheckboxes(config.editorDebugDrawMask, Engine::EDITOR_OBJECT_ALL, OBJECT_TYPES);
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Light and volume gizmos (ranges, bounds): none, selected entities or all, per type"); }

            ImGui::SameLine(0.0f, spacing);
            ImGui::SetNextItemWidth(comboW);
            const uint32_t physicsMask = config.editorPhysicsDebugMask;
            if (ImGui::BeginCombo("##physics_debug", (physicsMask & physicsAll) == 0 ? "No Physics" : (physicsMask & Engine::PHYSICS_DEBUG_ALL_BODIES) ? "Physics: All" : "Physics*")) {
                uint32_t bodySets = config.editorPhysicsDebugMask & physicsAll;
                flagCheckboxes(bodySets, physicsAll, PHYSICS_TYPES);
                config.editorPhysicsDebugMask = (config.editorPhysicsDebugMask & ~physicsAll) | bodySets;
                ImGui::SeparatorText("Colour");
                for (const FlagItem& item : PHYSICS_COLORS) {
                    if (ImGui::RadioButton(item.label, (config.editorPhysicsDebugMask & physicsColorBits) == item.bit)) {
                        config.editorPhysicsDebugMask = (config.editorPhysicsDebugMask & ~physicsColorBits) | item.bit;
                        bChanged = true;
                    }
                }
                ImGui::SeparatorText("Per body");
                for (const FlagItem& item : PHYSICS_OPTIONS) {
                    bChanged |= ImGui::CheckboxFlags(item.label, &config.editorPhysicsDebugMask, item.bit);
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Physics bodies drawn: the union of the checked sets"); }

            if (bChanged) {
                Engine::WriteProjectConfig(config, state->allocator);
            }
        }
    }
    ImGui::End();
}

static void DrawDetailsPanel(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const glm::vec3& centroid, int transformCount)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_DETAILS];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_DETAILS].title, &bOpen)) {
        ImGui::Checkbox("Expose all components", &state->editor.bExposeAllComponents);
        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Show engine-managed components (read-only)"); }
        ImGui::Separator();

        if (state->editor.selectedEntities.Size() == 1) {
            entt::entity entity = state->editor.selectedEntities[0];
            ImGui::Text("Entity: %u", static_cast<uint32_t>(entity));
            if (const auto* stable = registry.TryGet<Component::StableIdComponent>(entity)) {
                ImGui::SameLine();
                ImGui::TextDisabled("(order: %llu)", stable->sortOrder);
            }

            if (entity == state->editor.editingPrefabEntity && IsEditingPrefab(state, registry)) {
                const auto* meta = registry.Assets().GetPrefabMetadata(state->editor.editingPrefabId);
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Editing prefab: %s", meta ? meta->prefabName.c_str() : "?");
                if (ImGui::Button("Apply")) { ApplyPrefabEdit(ctx, state, registry); }
                ImGui::SameLine();
                if (ImGui::Button("Stop Editing")) { StopPrefabEdit(state, registry); }
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Changes since the last Apply are dropped"); }
                ImGui::Separator();
            }
            else if (const auto* prefabInst = registry.TryGet<Component::PrefabInstanceComponent>(entity)) {
                const auto* meta = registry.Assets().GetPrefabMetadata(prefabInst->prefabId);
                ImGui::TextColored(ImVec4(0.4f, 0.7f, 1.0f, 1.0f), "Prefab: %s", meta ? meta->prefabName.c_str() : prefabInst->prefabId.ToString());
                ImGui::BeginDisabled(!meta || IsEditingPrefab(state, registry) || IsRunning(state) || !ctx->bGameLoaded);
                if (ImGui::Button("Edit Prefab")) {
                    const auto& viewData = registry.FrameMut<Render::RenderView>().currentViewData;
                    const entt::entity copy = BeginPrefabEdit(ctx, state, registry, prefabInst->prefabId, viewData.cameraPos + glm::normalize(viewData.cameraForward) * 5.0f);
                    if (copy != entt::null) {
                        state->editor.selectedFolders.Clear();
                        state->editor.selectedEntities.Clear();
                        state->editor.selectedEntities.PushBack(copy);
                    }
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Unpack")) {
                    registry.Remove<Component::PrefabInstanceComponent>(entity);
                    MarkEntitiesModified(state, state->editor.selectedEntities, registry);
                }
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Detach from the prefab; the entity keeps its components and stops receiving prefab changes"); }
                ImGui::Separator();
            }

            if (state->editor.selectedEntities.Size() == 1) {
                DrawComponentPanels(ctx, state, registry);
            }

            ImGui::Spacing();
            ImGui::SetNextWindowSize(ImVec2(250, 0));
            if (ImGui::Button("Add Component"))
                ImGui::OpenPopup("add_component_popup");

            if (ImGui::BeginPopup("add_component_popup")) {
                ImGui::SetNextItemWidth(-1);
                ImGui::InputText("##compsearch", state->editor.addComponentSearch, sizeof(state->editor.addComponentSearch));

                for (auto& entry : state->componentRegistry.registry) {
                    if (entry.hidden) { continue; }
                    if (state->editor.addComponentSearch[0] && !strstr(entry.name, state->editor.addComponentSearch)) { continue; }
                    bool disabled = entry.has(ctx, state, registry, entity) || !entry.canAdd(ctx, state, registry, entity);
                    if (disabled) {
                        ImGui::BeginDisabled(true);
                        ImGui::MenuItem(entry.name);
                        ImGui::EndDisabled();
                    }
                    else {
                        if (ImGui::MenuItem(entry.name)) {
                            CreateComponent(ctx, state, registry, entity, entry.typeId);
                            MarkSceneModified(state, state->scene.currentSceneId);
                        }
                    }
                }
                ImGui::EndPopup();
            }
        }
        else if (state->editor.selectedEntities.Size() > 1) {
            DrawMultiSelectEditor(ctx, state, registry, centroid, transformCount);
            DrawComponentPanels(ctx, state, registry);
        }
    }
    ImGui::End();
}

static void DrawComponentPanels(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    auto& entities = state->editor.selectedEntities;
    const bool bMulti = entities.Size() > 1;
    const StringID transformType = Engine::TypeSID<Component::TransformComponent>();
    const StringID nameType = Engine::TypeSID<Component::NameComponent>();
    Engine::EditContext edit(ctx, state, registry, Core::Span<const entt::entity>(entities.Data(), entities.Size()));

    Engine::ComponentEntry* entryToRemove = nullptr;
    for (Engine::ComponentEntry& entry : state->componentRegistry.registry) {
        if (entry.hideInInspector && (bMulti || !state->editor.bExposeAllComponents)) { continue; }
        if (bMulti && (entry.typeId == transformType || entry.typeId == nameType)) { continue; }
        bool bShared = true;
        for (const entt::entity e : entities) {
            if (!entry.has(ctx, state, registry, e)) {
                bShared = false;
                break;
            }
        }
        if (!bShared) { continue; }

        const bool bReadOnly = entry.hideInInspector;
        if (bReadOnly) { ImGui::BeginDisabled(true); }
        const Engine::ComponentEditorResult result = entry.drawEditor(ctx, state, registry, edit, entry.name);
        if (bReadOnly) { ImGui::EndDisabled(); }

        if (result.bRequestRemoval && !entry.hidden) {
            entryToRemove = &entry;
        }
    }

    if (entryToRemove) {
        for (const entt::entity e : entities) {
            entryToRemove->remove(ctx, state, registry, e);
        }
        MarkEntitiesModified(state, entities, registry);
    }
}

static void DrawSelectionGizmos(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const glm::mat4& view, const glm::mat4& proj, const glm::vec3& multiGizmoCentroid, bool bJustSelected)
{
    if (!state->editor.bExclusiveGizmoActive && !bJustSelected && !state->editor.selectedEntities.IsEmpty()) {
        if (state->editor.selectedEntities.Size() == 1) {
            entt::entity entity = state->editor.selectedEntities[0];
            if (auto* transform = registry.TryGetMut<Component::TransformComponent>(entity)) {
                glm::mat4 parentWorld(1.0f);
                if (auto* h = registry.TryGet<Component::HierarchyComponent>(entity); h && registry.Valid(h->parent)) {
                    parentWorld = Component::ComputeWorldTransform(registry, h->parent).GetMatrix();
                }
                glm::mat4 model = parentWorld * Component::GetMatrix(*transform);
                float snapArr[3] = {};
                float* snap = nullptr;
                if (state->editor.bSnapEnabled) {
                    if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE)
                        snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapTranslation;
                    else if (state->editor.currentGizmoOperation == ImGuizmo::ROTATE)
                        snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapRotation;
                    else
                        snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapScale;
                    snap = snapArr;
                }

                ImGuizmo::PushID(Editor::GizmoId::PRIMARY_TRANSFORM);
                ImGuizmo::Manipulate(
                    glm::value_ptr(view),
                    glm::value_ptr(proj),
                    state->editor.currentGizmoOperation,
                    state->editor.currentGizmoMode,
                    glm::value_ptr(model),
                    nullptr,
                    snap
                );

                const bool bUsing = ImGuizmo::IsUsing();
                ImGuizmo::PopID();
                if (bUsing) {
                    state->editor.undo.Begin(ctx, state, registry, Engine::TypeSID<Component::TransformComponent>(), Core::Span<const entt::entity>(&entity, 1));
                    const glm::mat4 localModel = glm::inverse(parentWorld) * model;
                    const glm::vec3 scale{glm::length(glm::vec3(localModel[0])), glm::length(glm::vec3(localModel[1])), glm::length(glm::vec3(localModel[2]))};
                    switch (state->editor.currentGizmoOperation) {
                        case ImGuizmo::TRANSLATE: {
                            glm::vec3 translation = glm::vec3(localModel[3]);
                            if (state->editor.bSnapEnabled && state->editor.bSnapWorldGrid) {
                                const float g = state->editor.snapTranslation;
                                for (int axis = 0; axis < 3; ++axis) {
                                    if (glm::abs(translation[axis] - transform->translation[axis]) > POSITION_EPSILON) {
                                        translation[axis] = glm::round(translation[axis] / g) * g;
                                    }
                                    else {
                                        translation[axis] = transform->translation[axis];
                                    }
                                }
                            }
                            transform->translation = translation;
                            break;
                        }
                        case ImGuizmo::ROTATE: {
                            const glm::mat3 basis(glm::vec3(localModel[0]) / scale.x, glm::vec3(localModel[1]) / scale.y, glm::vec3(localModel[2]) / scale.z);
                            transform->rotation = glm::normalize(glm::quat_cast(basis));
                            break;
                        }
                        case ImGuizmo::SCALE:
                            transform->scale = state->editor.bUniformScaleMode ? glm::vec3((scale.x + scale.y + scale.z) / 3.0f) : scale;
                            break;
                        default:
                            break;
                    }
                    registry.Set<Component::DirtyTransformRequest>(entity);
                    if (auto* sc = registry.TryGet<Component::SceneRuntime>(entity)) {
                        MarkSceneModified(state, sc->sceneId);
                    }
                }
            }
        }
        else if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE) {
            // With one shared parent the gizmo and the grid follow the parent's axes, and the first selected entity is the one that lands on the grid.
            entt::entity reference = entt::null;
            entt::entity commonParent = entt::null;
            bool bCommonParent = true;
            for (const entt::entity entity : state->editor.selectedEntities) {
                if (!registry.Has<Component::TransformComponent>(entity)) { continue; }
                const auto* h = registry.TryGet<Component::HierarchyComponent>(entity);
                const entt::entity parent = h && registry.Valid(h->parent) ? h->parent : entt::null;
                if (reference == entt::null) {
                    reference = entity;
                    commonParent = parent;
                }
                else if (parent != commonParent) {
                    bCommonParent = false;
                }
            }
            if (reference == entt::null) { return; }
            const bool bParentSpace = bCommonParent && commonParent != entt::null;
            const Transform frame = bParentSpace ? Component::ComputeWorldTransform(registry, commonParent) : Transform::IDENTITY;
            const glm::mat4 frameInverse = glm::inverse(frame.GetMatrix());

            float snapArr[3] = {};
            float* snap = nullptr;
            if (state->editor.bSnapEnabled) {
                snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapTranslation;
                snap = snapArr;
            }

            glm::mat4 gizmoMatrix = glm::translate(glm::mat4(1.0f), multiGizmoCentroid) * glm::mat4_cast(frame.rotation);
            ImGuizmo::PushID(Editor::GizmoId::MULTI_SELECT_TRANSFORM);
            ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(proj), ImGuizmo::TRANSLATE, bParentSpace ? ImGuizmo::LOCAL : ImGuizmo::WORLD, glm::value_ptr(gizmoMatrix), nullptr, snap);
            const bool bUsing = ImGuizmo::IsUsing();
            ImGuizmo::PopID();

            if (bUsing) {
                state->editor.undo.Begin(ctx, state, registry, Engine::TypeSID<Component::TransformComponent>(),
                                         Core::Span<const entt::entity>(state->editor.selectedEntities.Data(), state->editor.selectedEntities.Size()));
                if (!state->editor.bTranslateGizmoDragging) {
                    state->editor.bTranslateGizmoDragging = true;
                    for (auto e : state->editor.selectedEntities) {
                        if (auto* sc = registry.TryGet<Component::SceneRuntime>(e)) {
                            MarkSceneModified(state, sc->sceneId);
                        }
                    }
                }

                glm::vec3 delta = glm::vec3(frameInverse * glm::vec4(glm::vec3(gizmoMatrix[3]) - multiGizmoCentroid, 0.0f));
                const glm::vec3 referencePos = bParentSpace ? registry.Get<Component::TransformComponent>(reference).translation
                                                            : Component::ComputeWorldTransform(registry, reference).translation;
                const bool bGrid = state->editor.bSnapEnabled && state->editor.bSnapWorldGrid && state->editor.snapTranslation > 0.0f;
                for (int axis = 0; axis < 3; ++axis) {
                    if (glm::abs(delta[axis]) <= POSITION_EPSILON) {
                        delta[axis] = 0.0f;
                    }
                    else if (bGrid) {
                        const float g = state->editor.snapTranslation;
                        delta[axis] = glm::round((referencePos[axis] + delta[axis]) / g) * g - referencePos[axis];
                    }
                }

                for (auto entity : state->editor.selectedEntities) {
                    auto* transform = registry.TryGetMut<Component::TransformComponent>(entity);
                    if (!transform) continue;

                    if (bParentSpace) {
                        transform->translation += delta;
                    }
                    else {
                        Transform world = Component::ComputeWorldTransform(registry, entity);
                        world.translation += delta;
                        Transform parentWorld = Transform::IDENTITY;
                        if (auto* h = registry.TryGet<Component::HierarchyComponent>(entity); h && registry.Valid(h->parent)) {
                            parentWorld = Component::ComputeWorldTransform(registry, h->parent);
                        }
                        transform->translation = Component::ComposeLocalFromWorld(parentWorld, world).translation;
                    }

                    registry.Set<Component::DirtyTransformRequest>(entity);
                    if (state->inputContext != Engine::InputContext::Editor) {
                        registry.Set<Component::TeleportPhysicsTransformRequest>(entity);
                    }
                }
            }
            else {
                state->editor.bTranslateGizmoDragging = false;
            }
        }
        else if (state->editor.currentGizmoOperation != ImGuizmo::SCALE) {
            float snapArr[3] = {};
            float* snap = nullptr;
            if (state->editor.bSnapEnabled) {
                if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE)
                    snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapTranslation;
                else
                    snapArr[0] = snapArr[1] = snapArr[2] = state->editor.snapRotation;
                snap = snapArr;
            }

            glm::mat4 gizmoMatrix = glm::translate(glm::mat4(1.0f), multiGizmoCentroid);
            glm::mat4 deltaMatrix(1.0f);
            ImGuizmo::PushID(Editor::GizmoId::MULTI_SELECT_TRANSFORM);
            ImGuizmo::Manipulate(
                glm::value_ptr(view),
                glm::value_ptr(proj),
                state->editor.currentGizmoOperation,
                ImGuizmo::WORLD,
                glm::value_ptr(gizmoMatrix),
                glm::value_ptr(deltaMatrix),
                snap
            );
            const bool bUsing = ImGuizmo::IsUsing();
            ImGuizmo::PopID();

            if (bUsing) {
                state->editor.undo.Begin(ctx, state, registry, Engine::TypeSID<Component::TransformComponent>(),
                                         Core::Span<const entt::entity>(state->editor.selectedEntities.Data(), state->editor.selectedEntities.Size()));
                if (!state->editor.bMultiGizmoDragging) {
                    state->editor.multiGizmoPrevTranslation = multiGizmoCentroid;
                    state->editor.bMultiGizmoDragging = true;
                    for (auto e : state->editor.selectedEntities) {
                        if (auto* sc = registry.TryGet<Component::SceneRuntime>(e)) {
                            MarkSceneModified(state, sc->sceneId);
                        }
                    }
                }

                glm::vec3 deltaTranslation{0.0f};
                if (state->editor.currentGizmoOperation == ImGuizmo::TRANSLATE) {
                    float t[3], r[3], s[3];
                    ImGuizmo::DecomposeMatrixToComponents(glm::value_ptr(gizmoMatrix), t, r, s);
                    glm::vec3 newT = {t[0], t[1], t[2]};
                    if (state->editor.bSnapEnabled && state->editor.bSnapWorldGrid) {
                        const float g = state->editor.snapTranslation;
                        for (int axis = 0; axis < 3; ++axis) {
                            if (glm::abs(newT[axis] - state->editor.multiGizmoPrevTranslation[axis]) > POSITION_EPSILON) {
                                newT[axis] = glm::round(newT[axis] / g) * g;
                            }
                            else {
                                newT[axis] = state->editor.multiGizmoPrevTranslation[axis];
                            }
                        }
                    }
                    deltaTranslation = newT - state->editor.multiGizmoPrevTranslation;
                    state->editor.multiGizmoPrevTranslation = newT;
                }

                const glm::quat deltaRotation = glm::normalize(glm::quat_cast(glm::mat3(deltaMatrix)));

                for (auto entity : state->editor.selectedEntities) {
                    auto* transform = registry.TryGetMut<Component::TransformComponent>(entity);
                    if (!transform) continue;

                    Transform world = Component::ComputeWorldTransform(registry, entity);
                    world.translation += deltaTranslation;
                    const glm::vec3 rel = world.translation - multiGizmoCentroid;
                    world.translation = multiGizmoCentroid + deltaRotation * rel;
                    world.rotation = glm::normalize(deltaRotation * world.rotation);

                    Transform parentWorld = Transform::IDENTITY;
                    if (auto* h = registry.TryGet<Component::HierarchyComponent>(entity); h && registry.Valid(h->parent)) {
                        parentWorld = Component::ComputeWorldTransform(registry, h->parent);
                    }
                    const Transform local = Component::ComposeLocalFromWorld(parentWorld, world);
                    transform->translation = local.translation;
                    transform->rotation = local.rotation;

                    registry.Set<Component::DirtyTransformRequest>(entity);
                    if (state->inputContext != Engine::InputContext::Editor) {
                        registry.Set<Component::TeleportPhysicsTransformRequest>(entity);
                    }
                }
            }
            else {
                state->editor.bMultiGizmoDragging = false;
                state->editor.multiGizmoPrevTranslation = {};
            }
        }
    }
}

static void DrawSceneStatsWindow(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_SCENE_STATS];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_SCENE_STATS].title, &bOpen)) {
        ImGui::Checkbox("Enable Physics", &state->physics.bEnabled);

        ImGui::SeparatorText("Meshes");
        ImGui::Text("Static:     %zu", registry.View<Component::StaticMeshComponent>().size());
        ImGui::Text("Procedural: %zu", registry.View<Component::ProceduralMeshComponent>().size());
        ImGui::Text("Spline:     %zu", registry.View<Component::SplineMeshComponent>().size());
        ImGui::Text("Text:       %zu", registry.View<Component::TextComponent>().size());
        ImGui::Text("Text3D:     %zu", registry.View<Component::Text3DComponent>().size());

        ImGui::SeparatorText("Lights");
        ImGui::Text("Area:   %zu", registry.View<Component::AreaLightComponent>().size());
        ImGui::Text("Sphere: %zu", registry.View<Component::SphereLightComponent>().size());
    }
    ImGui::End();
}

static void DrawPacingSection(const Engine::EngineContext* ctx, const Engine::EngineState* state)
{
    const Engine::PacingSummary s = ctx->framePacingOverride->Summarize(state->debug.pacingLeadOverrideMs);
    const char* source = s.grid.source == Render::VsyncGridSource::Vblank ? "vblank" : "present complete";
    ImGui::Text("Grid %.3f ms (%.1f Hz), %s, %s", s.grid.periodUs / 1000.0, s.grid.periodUs > 0.0 ? 1e6 / s.grid.periodUs : 0.0, source, s.grid.bValid ? "locked" : "not locked");
    ImGui::Text("Every %u vsync(s), lead %.2f ms, %s", s.interval, s.leadMs, state->debug.pacingLeadOverrideMs > 0.0f ? "fixed" : "adaptive");
    ImGui::Text("Last second: %u frames, %u shown, %u late, %u dropped", s.frames, s.shown, s.late, s.dropped);

    constexpr ImGuiTableFlags TABLE_FLAGS = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable("##pacing", 4, TABLE_FLAGS)) {
        ImGui::TableSetupColumn("ms");
        ImGui::TableSetupColumn("p50");
        ImGui::TableSetupColumn("p95");
        ImGui::TableSetupColumn("p99");
        ImGui::TableHeadersRow();
        const auto row = [](const char* name, float p50, float p95, float p99) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);
            for (const float value : {p50, p95, p99}) {
                ImGui::TableNextColumn();
                if (value >= 0.0f) { ImGui::Text("%.2f", value); }
                else { ImGui::TextDisabled("-"); }
            }
        };
        row("tick -> GPU done", s.tickToGpuDoneP50P95P99[0], s.tickToGpuDoneP50P95P99[1], s.tickToGpuDoneP50P95P99[2]);
        row("tick -> shown", s.tickToShownP50P95P99[0], s.tickToShownP50P95P99[1], s.tickToShownP50P95P99[2]);
        for (uint32_t i = 0; i < Engine::FRAME_STAGE_COUNT; ++i) {
            row(Engine::FRAME_STAGE_NAMES[i], s.stageP50[i], s.stageP95[i], -1.0f);
        }
        ImGui::EndTable();
    }
}

static void DrawPerformanceWindow(Engine::EngineContext* ctx, Engine::EngineState* state)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_PERFORMANCE];
    if (!bOpen) { return; }
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_PERFORMANCE].title, &bOpen)) {
        if (ImGui::CollapsingHeader("Pacing", ImGuiTreeNodeFlags_DefaultOpen)) { DrawPacingSection(ctx, state); }
    }
    ImGui::End();
}

static void DrawUndoSnapshot(Engine::EngineState* state, const Engine::ComponentEntry* entry, const char* text, uint32_t size)
{
    if (entry == nullptr || entry->fillDefaults == nullptr) {
        ImGui::TextUnformatted(text, text + size);
        return;
    }
    Core::Vector<std::byte> expanded(state->allocator, Core::AllocTag::EngineState);
    Core::TextWriter w(expanded, true);
    entry->fillDefaults(Core::TextReader(text, size), w);
    const char* out = reinterpret_cast<const char*>(expanded.Data());
    ImGui::TextUnformatted(out, out + expanded.Size());
}

static void DrawUndoRecord(Engine::EngineState* state, const Engine::UndoRecord& record, bool bPending, int32_t id, Engine::SystemRegistry& registry)
{
    const size_t* index = state->componentRegistry.registryMapping.Find(record.typeId);
    const Engine::ComponentEntry* entry = index ? &state->componentRegistry.registry[*index] : nullptr;
    const char* typeName = entry ? entry->name : "(unknown type)";

    ImGui::PushID(id);
    if (ImGui::TreeNode("record", "%s  x%u", typeName, static_cast<uint32_t>(record.entries.Size()))) {
        for (uint32_t i = 0; i < record.entries.Size(); ++i) {
            const Engine::UndoEntry& u = record.entries[i];
            const entt::entity e = FindEntity(state, u.stableId, registry);
            const auto* nc = e != entt::null ? registry.TryGet<Component::NameComponent>(e) : nullptr;
            const char* entityName = e == entt::null ? "(entity gone)" : nc ? nc->name.c_str() : "(unnamed)";
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::TreeNode("entity", "%s  [%016llx]", entityName, static_cast<unsigned long long>(u.stableId.id))) {
                const char* data = reinterpret_cast<const char*>(record.data.Data());
                ImGui::SeparatorText("before");
                DrawUndoSnapshot(state, entry, data + u.beforeOffset, u.beforeSize);
                ImGui::SeparatorText("after");
                if (bPending) { ImGui::TextDisabled("(interaction in progress)"); }
                else { DrawUndoSnapshot(state, entry, data + u.afterOffset, u.afterSize); }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

static void DrawUndoHistoryWindow(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    bool& bOpen = state->editor.windowOpen[EDITOR_WINDOW_UNDO_HISTORY];
    if (!bOpen) { return; }

    Engine::UndoStack& undo = state->editor.undo;
    if (ImGui::Begin(EDITOR_WINDOWS[EDITOR_WINDOW_UNDO_HISTORY].title, &bOpen)) {
        ImGui::BeginDisabled(!undo.CanUndo());
        if (ImGui::Button("Undo")) { undo.Undo(ctx, state, registry); }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!undo.CanRedo());
        if (ImGui::Button("Redo")) { undo.Redo(ctx, state, registry); }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Clear")) { undo.Clear(); }

        const Core::Span<const Engine::UndoRecord> undoRecords = undo.UndoRecords();
        const Core::Span<const Engine::UndoRecord> redoRecords = undo.RedoRecords();
        ImGui::Text("%u undo, %u redo (max %u)", static_cast<uint32_t>(undoRecords.Size()), static_cast<uint32_t>(redoRecords.Size()), Engine::UndoStack::MAX_RECORDS);

        int32_t id = 0;
        if (const Engine::UndoRecord* pending = undo.Pending()) {
            ImGui::SeparatorText("In progress");
            DrawUndoRecord(state, *pending, true, id++, registry);
        }

        ImGui::SeparatorText("Redo (next first)");
        for (size_t i = redoRecords.Size(); i-- > 0;) {
            DrawUndoRecord(state, redoRecords[i], false, id++, registry);
        }

        ImGui::SeparatorText("Undo (next first)");
        for (size_t i = undoRecords.Size(); i-- > 0;) {
            DrawUndoRecord(state, undoRecords[i], false, id++, registry);
        }
    }
    ImGui::End();
}
}
