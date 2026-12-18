//
// Created by William on 2026-09-05.
//

#include "game_mcp_tools.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <utility>
#include <variant>

#include "core/time/frame_stamp.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/mcp/mcp_tool.h"
#include "engine/components/common_components.h"
#include "engine/components/core_components.h"
#include "engine/components/scene_components.h"
#include "engine/components/common/stable_id_component.h"
#include "engine/components/render/procedural_mesh_component.h"
#include "engine/components/render/spline_mesh_component.h"
#include "engine/components/render/static_mesh_primitive_component.h"
#include "engine/components/render/skinned_mesh_component.h"
#include "engine/components/render/text3d_component.h"
#include "engine/material_manager.h"
#include "game/fwd_components.h"
#include "engine/console/console.h"
#include "engine/editor/playtest_system.h"
#include "engine/systems/scene_system.h"
#include "engine/components/physics/physics_body_component.h"
#include "physics/physics_world.h"

namespace Game
{
using Engine::MCP::Call;
using Engine::MCP::ToolResult;

static constexpr int64_t FIND_DEFAULT_LIMIT = 20;
static constexpr int64_t FIND_MAX_LIMIT = 200;
static constexpr int64_t LIST_DEFAULT_LIMIT = 1000;
static constexpr int64_t LIST_MAX_LIMIT = 10000;
static constexpr size_t MAX_COMMAND_OUTPUT_LINES = 64;

static ToolResult ExecConsoleCommand(Engine::EngineContext* ctx, Engine::EngineState* state, Call& call)
{
    const char* command = call.GetString("command", "");
    if (!*command) {
        call.SetError("Missing command");
        return ToolResult::Error;
    }

    Engine::Console::ConsoleState& console = state->console;
    const uint64_t printedBefore = console.totalPrinted;
    const bool bOk = Engine::Console::ExecuteCommand(ctx, state, command);

    const size_t printed = static_cast<size_t>(std::min<uint64_t>(console.totalPrinted - printedBefore, console.lines.Size()));
    const size_t first = console.lines.Size() - printed;
    call.SetBool("ok", bOk);
    call.BeginArray("output");
    for (size_t i = first + 1; i < console.lines.Size() && i - first - 1 < MAX_COMMAND_OUTPUT_LINES; ++i) {
        call.PushString(console.lines[i].c_str());
    }
    call.End();
    call.SetBool("outputTruncated", printed > MAX_COMMAND_OUTPUT_LINES + 1);
    if (!bOk) {
        call.SetError(Core::InlineString<256>::Format("Unknown or empty console command: %s", command).c_str());
        return ToolResult::Error;
    }
    return ToolResult::Complete;
}

static ToolResult ListConsoleCommands(Engine::EngineContext*, Engine::EngineState* state, Call& call)
{
    const char* prefix = call.GetString("prefix", "");
    const size_t prefixLen = strlen(prefix);
    call.BeginArray("commands");
    for (size_t i = 0; i < Engine::Console::GetCommandCount(state); ++i) {
        const Engine::Console::CommandInfo info = Engine::Console::GetCommandInfo(state, i);
        if (strncmp(info.name, prefix, prefixLen) != 0) { continue; }
        call.PushObject();
        call.SetString("name", info.name);
        call.SetString("help", info.help);
        call.End();
    }
    call.End();
    call.SetInt("total", static_cast<int64_t>(Engine::Console::GetCommandCount(state)));
    return ToolResult::Complete;
}

static void WriteTransform(Call& call, const char* key, const Vec3& translation, const Quat& rotation, const Vec3& scale)
{
    call.BeginObject(key);
    call.BeginArray("translation");
    call.PushFloat(translation.x);
    call.PushFloat(translation.y);
    call.PushFloat(translation.z);
    call.End();
    call.BeginArray("rotation");
    call.PushFloat(rotation.x);
    call.PushFloat(rotation.y);
    call.PushFloat(rotation.z);
    call.PushFloat(rotation.w);
    call.End();
    call.BeginArray("scale");
    call.PushFloat(scale.x);
    call.PushFloat(scale.y);
    call.PushFloat(scale.z);
    call.End();
    call.End();
}

static void WriteAuthoredMaterial(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Call& call, const entt::entity entity)
{
    Assets::MaterialID id{};
    if (const auto* c = registry.TryGet<Component::ProceduralMeshComponent>(entity)) { id = c->material; }
    else if (const auto* c = registry.TryGet<Component::SplineMeshComponent>(entity)) { id = c->material; }
    else if (const auto* c = registry.TryGet<Component::Text3DComponent>(entity)) { id = c->material; }
    else if (const auto* c = registry.TryGet<Component::StaticMeshPrimitiveComponent>(entity)) { id = c->materialOverride; }
    if (!id.IsValid()) {
        call.SetNull("material");
        return;
    }
    const Assets::Material* material = registry.Service<Engine::MaterialManager>().GetMaterial(id);
    call.BeginObject("material");
    call.SetString("id", Engine::MCP::HexId(id.id).c_str());
    if (material) { call.SetString("name", material->name.c_str()); } else { call.SetNull("name"); }
    call.SetBool("missing", material == nullptr);
    call.End();
}

static void WriteVec3(Call& call, const char* key, const Vec3& v)
{
    call.BeginArray(key);
    call.PushFloat(v.x);
    call.PushFloat(v.y);
    call.PushFloat(v.z);
    call.End();
}

static void WritePhysicsState(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Call& call, const entt::entity entity)
{
    const auto* body = Component::FindBody(registry, entity);
    if (!body) {
        call.SetNull("physics");
        return;
    }
    const Physics::PhysicsWorld* physics = &registry.Service<Physics::PhysicsWorld>();
    const Physics::BodyState bodyState = physics->GetBodyState(body->bodyID);

    call.BeginObject("physics");
    const char* MOTION_TYPES[] = {"Static", "Kinematic", "Dynamic"};
    call.SetString("motionType", MOTION_TYPES[static_cast<uint32_t>(bodyState.motionType)]);
    call.SetBool("awake", bodyState.bAwake);
    call.SetInt("objectLayer", static_cast<int64_t>(bodyState.objectLayer));
    WriteVec3(call, "linearVelocity", bodyState.linearVelocity);
    WriteVec3(call, "angularVelocity", bodyState.angularVelocity);

    constexpr size_t MAX_TOUCHING = 16;
    call.BeginArray("touching");
    for (const Physics::BodyTouch& touch : physics->QueryTouching(&ctx->gameplayArena.Get(), body->bodyID, 0.01f, MAX_TOUCHING)) {
        call.PushObject();
        const entt::entity other = Component::EntityFromBodyUserData(registry, physics->GetUserData(touch.body));
        const auto* otherStable = other != entt::null ? registry.TryGet<Component::StableIdComponent>(other) : nullptr;
        const auto* otherName = other != entt::null ? registry.TryGet<Component::NameComponent>(other) : nullptr;
        if (otherStable) { call.SetString("stableId", Engine::MCP::HexId(otherStable->id.id).c_str()); } else { call.SetNull("stableId"); }
        call.SetString("name", otherName ? otherName->name.c_str() : "");
        call.SetBool("awake", physics->IsAwake(touch.body));
        call.SetInt("contacts", touch.contacts);
        call.SetInt("subShapes", static_cast<int64_t>(touch.subShapes));
        call.SetFloat("maxPenetration", touch.maxPenetration);
        call.End();
    }
    call.End();
    call.End();
}

static void WriteEntityDetail(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Call& call, const entt::entity entity)
{
    const auto* stable = registry.TryGet<Component::StableIdComponent>(entity);
    const auto* name = registry.TryGet<Component::NameComponent>(entity);
    const auto* scene = registry.TryGet<Component::SceneRuntime>(entity);
    const auto* local = registry.TryGet<Component::TransformComponent>(entity);
    const auto* world = registry.TryGet<Component::WorldTransformRuntime>(entity);
    const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(entity);

    call.SetInt("entity", static_cast<int64_t>(entt::to_integral(entity)));
    if (stable) { call.SetString("stableId", Engine::MCP::HexId(stable->id.id).c_str()); } else { call.SetNull("stableId"); }
    call.SetString("name", name ? name->name.c_str() : "");
    if (scene) { call.SetString("sceneId", Engine::MCP::HexId(scene->sceneId.id).c_str()); } else { call.SetNull("sceneId"); }
    if (local) { WriteTransform(call, "localTransform", local->translation, local->rotation, local->scale); } else { call.SetNull("localTransform"); }
    if (world) { WriteTransform(call, "worldTransform", world->translation, world->rotation, world->scale); } else { call.SetNull("worldTransform"); }
    if (hierarchy && hierarchy->parentStableId.IsValid()) { call.SetString("parentStableId", Engine::MCP::HexId(hierarchy->parentStableId.id).c_str()); } else { call.SetNull("parentStableId"); }
    WriteAuthoredMaterial(ctx, state, registry, call, entity);
    WritePhysicsState(ctx, state, registry, call, entity);

    call.BeginArray("components");
    const Engine::ComponentRegistry& components = state->componentRegistry;
    for (size_t i = 0; i < components.registry.Size(); ++i) {
        const Engine::ComponentEntry& entry = components.registry[i];
        if (entry.has && entry.has(ctx, state, registry, entity)) {
            call.PushString(entry.name);
        }
    }
    call.End();
}

static entt::entity FindByStableIdArg(Engine::EngineState* state, Call& call, const char* key, Engine::SystemRegistry& registry)
{
    uint64_t raw = 0;
    if (!Engine::MCP::ParseHexId(call.GetString(key, ""), raw)) {
        return entt::null;
    }
    return Engine::FindEntity(state, StringID(raw), registry);
}

static ToolResult GetEntity(Engine::EngineContext* ctx, Engine::EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/get_entity"};
    const entt::entity entity = FindByStableIdArg(state, call, "stableId", registry);
    if (entity == entt::null) {
        call.SetError("No live entity with that stableId; expected 16 hex digits as returned by query_scene");
        return ToolResult::Error;
    }
    WriteEntityDetail(ctx, state, registry, call, entity);
    return ToolResult::Complete;
}

static ToolResult FindEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/find_entities"};
    const std::string_view needle = call.GetString("nameContains", "");
    const int64_t limit = std::clamp<int64_t>(call.GetInt("limit", FIND_DEFAULT_LIMIT), 1, FIND_MAX_LIMIT);
    int64_t matched = 0;

    call.BeginArray("entities");
    for (const auto [entity, name] : registry.View<Component::NameComponent>().each()) {
        if (!name.name.Contains(needle, Core::CaseSensitivity::Insensitive)) { continue; }
        if (matched++ >= limit) { continue; }
        call.PushObject();
        WriteEntityDetail(ctx, state, registry, call, entity);
        call.End();
    }
    call.End();
    call.SetInt("total", matched);
    call.SetInt("limit", limit);
    return ToolResult::Complete;
}

static bool ReadVec3Arg(const Call& call, const char* key, Vec3& out)
{
    if (call.GetArraySize(key) != 3) { return false; }
    out = Vec3(static_cast<float>(call.GetArrayFloat(key, 0)), static_cast<float>(call.GetArrayFloat(key, 1)), static_cast<float>(call.GetArrayFloat(key, 2)));
    return true;
}

static ToolResult ListEntities(Engine::EngineContext* ctx, Engine::EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/list_entities"};
    const std::string_view needle = call.GetString("nameContains", "");
    const bool bIncludeComponents = call.GetBool("includeComponents", false);
    const int64_t offset = std::max<int64_t>(call.GetInt("offset", 0), 0);
    const int64_t limit = std::clamp<int64_t>(call.GetInt("limit", LIST_DEFAULT_LIMIT), 1, LIST_MAX_LIMIT);

    AABB region{};
    const bool bRegion = ReadVec3Arg(call, "boundsMin", region.min) && ReadVec3Arg(call, "boundsMax", region.max);
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    const char* MOTION_TYPES[] = {"Static", "Kinematic", "Dynamic"};
    const Engine::ComponentRegistry& components = state->componentRegistry;

    int64_t matched = 0;
    int64_t written = 0;
    call.BeginArray("entities");
    for (const auto [entity, name] : registry.View<Component::NameComponent>().each()) {
        if (!name.name.Contains(needle, Core::CaseSensitivity::Insensitive)) { continue; }
        const auto* body = Component::FindBody(registry, entity);
        const auto* world = registry.TryGet<Component::WorldTransformRuntime>(entity);
        AABB bounds{};
        if (body) { bounds = physics.GetWorldBounds(body->bodyID); }
        else if (world) { bounds = AABB{world->translation, world->translation}; }
        if (bRegion && (!bounds.IsValid() || !bounds.Overlaps(region))) { continue; }
        if (matched++ < offset || written >= limit) { continue; }
        ++written;

        const auto* stable = registry.TryGet<Component::StableIdComponent>(entity);
        const auto* hierarchy = registry.TryGet<Component::HierarchyComponent>(entity);
        call.PushObject();
        if (stable) { call.SetString("stableId", Engine::MCP::HexId(stable->id.id).c_str()); } else { call.SetNull("stableId"); }
        call.SetString("name", name.name.c_str());
        if (hierarchy && hierarchy->parentStableId.IsValid()) { call.SetString("parentStableId", Engine::MCP::HexId(hierarchy->parentStableId.id).c_str()); } else { call.SetNull("parentStableId"); }
        if (world) { WriteTransform(call, "worldTransform", world->translation, world->rotation, world->scale); } else { call.SetNull("worldTransform"); }
        WriteAuthoredMaterial(ctx, state, registry, call, entity);
        if (body) {
            const Physics::BodyState bodyState = physics.GetBodyState(body->bodyID);
            call.BeginObject("physics");
            call.SetString("motionType", MOTION_TYPES[static_cast<uint32_t>(bodyState.motionType)]);
            call.SetInt("objectLayer", static_cast<int64_t>(bodyState.objectLayer));
            WriteVec3(call, "boundsMin", bounds.min);
            WriteVec3(call, "boundsMax", bounds.max);
            call.End();
        }
        else {
            call.SetNull("physics");
        }
        if (bIncludeComponents) {
            call.BeginArray("components");
            for (size_t i = 0; i < components.registry.Size(); ++i) {
                const Engine::ComponentEntry& entry = components.registry[i];
                if (entry.has && entry.has(ctx, state, registry, entity)) {
                    call.PushString(entry.name);
                }
            }
            call.End();
        }
        call.End();
    }
    call.End();
    call.SetInt("total", matched);
    call.SetInt("offset", offset);
    call.SetInt("returned", written);
    return ToolResult::Complete;
}

static ToolResult FindOverlaps(Engine::EngineContext* ctx, Engine::EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/find_overlaps"};
    const std::string_view needle = call.GetString("nameContains", "");
    const float minDepth = static_cast<float>(call.GetFloat("minDepth", 0.02));
    const int64_t limit = std::clamp<int64_t>(call.GetInt("limit", 500), 1, 5000);
    const Physics::PhysicsWorld& physics = registry.Service<Physics::PhysicsWorld>();
    const char* MOTION_TYPES[] = {"Static", "Kinematic", "Dynamic"};
    constexpr size_t MAX_TOUCHING = 64;

    auto matches = [&](entt::entity e) {
        const auto* name = e != entt::null ? registry.TryGet<Component::NameComponent>(e) : nullptr;
        return name && name->name.Contains(needle, Core::CaseSensitivity::Insensitive);
    };
    auto writeSide = [&](const char* key, entt::entity e, Physics::BodyHandle body) {
        const auto* stable = registry.TryGet<Component::StableIdComponent>(e);
        const auto* name = registry.TryGet<Component::NameComponent>(e);
        call.BeginObject(key);
        if (stable) { call.SetString("stableId", Engine::MCP::HexId(stable->id.id).c_str()); } else { call.SetNull("stableId"); }
        call.SetString("name", name ? name->name.c_str() : "");
        call.SetString("motionType", MOTION_TYPES[static_cast<uint32_t>(physics.GetBodyState(body).motionType)]);
        call.End();
    };

    int64_t bodies = 0;
    int64_t found = 0;
    call.BeginArray("overlaps");
    for (const auto [entity, name] : registry.View<Component::NameComponent>().each()) {
        if (!name.name.Contains(needle, Core::CaseSensitivity::Insensitive)) { continue; }
        const auto* body = Component::FindBody(registry, entity);
        if (!body) { continue; }
        ++bodies;
        for (const Physics::BodyTouch& touch : physics.QueryTouching(&ctx->gameplayArena.Get(), body->bodyID, 0.0f, MAX_TOUCHING)) {
            if (touch.maxPenetration < minDepth) { continue; }
            const entt::entity other = Component::EntityFromBodyUserData(registry, physics.GetUserData(touch.body));
            if (other == entity) { continue; }
            if (matches(other) && other < entity) { continue; }
            if (found++ >= limit) { continue; }
            call.PushObject();
            writeSide("a", entity, body->bodyID);
            if (other != entt::null) { writeSide("b", other, touch.body); } else { call.SetNull("b"); }
            call.SetFloat("depth", touch.maxPenetration);
            call.SetInt("contacts", touch.contacts);
            call.End();
        }
    }
    call.End();
    call.SetInt("bodies", bodies);
    call.SetInt("total", found);
    return ToolResult::Complete;
}

static bool ResolvePrefabArg(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const char* text, StringID& outId)
{
    uint64_t raw = 0;
    if (Engine::MCP::ParseHexId(text, raw) && registry.Assets().GetPrefabMetadata(StringID(raw))) {
        outId = StringID(raw);
        return true;
    }
    for (const auto kv : registry.Assets().GetPrefabCache()) {
        if (kv.value.prefabName == text) {
            outId = kv.key;
            return true;
        }
    }
    return false;
}

static bool ResolveModelArg(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, const char* text, Assets::ModelID& outId)
{
    uint64_t raw = 0;
    if (Engine::MCP::ParseHexId(text, raw) && registry.Assets().GetModelMetadata(Assets::ModelID(raw))) {
        outId = Assets::ModelID(raw);
        return true;
    }
    for (const auto kv : registry.Assets().GetModelCache()) {
        if (kv.value.name == text) {
            outId = kv.key;
            return true;
        }
    }
    return false;
}

static bool ResolveSkinnedModelArg(Engine::SystemRegistry& registry, const char* text, Assets::SkinnedModelID& outId)
{
    uint64_t raw = 0;
    if (Engine::MCP::ParseHexId(text, raw) && registry.Assets().GetSkinnedModelMetadata(Assets::SkinnedModelID(raw))) {
        outId = Assets::SkinnedModelID(raw);
        return true;
    }
    for (const auto kv : registry.Assets().GetSkinnedModelCache()) {
        if (kv.value.name == text) {
            outId = kv.key;
            return true;
        }
    }
    return false;
}

static bool SameShapeName(const char* a, const char* b)
{
    while (true) {
        while (*a == ' ') { ++a; }
        while (*b == ' ') { ++b; }
        if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b))) { return false; }
        if (*a == '\0') { return true; }
        ++a;
        ++b;
    }
}

static size_t FindProceduralShape(const char* name)
{
    for (size_t i = 1; i < std::variant_size_v<Assets::ProceduralParams>; ++i) {
        if (SameShapeName(name, Component::ProceduralShapeName(i))) { return i; }
    }
    return 0;
}

template<typename T>
static void ReadProceduralFields(const Call& call, T& shape)
{
    Core::ForEachField<T>([&](const auto& field) {
        using M = Core::FieldMemberType<decltype(field)>;
        auto& value = shape.*(field.member);
        if constexpr (std::is_same_v<M, bool>) {
            bool b = false;
            if (call.GetMemberBool("params", field.Key(), b)) { value = b; }
        }
        else if constexpr (std::is_floating_point_v<M>) {
            double d = 0.0;
            if (call.GetMemberNumber("params", field.Key(), d)) { value = static_cast<M>(d); }
        }
        else if constexpr (std::is_integral_v<M> || std::is_enum_v<M>) {
            double d = 0.0;
            if (call.GetMemberNumber("params", field.Key(), d)) { value = static_cast<M>(static_cast<int64_t>(d)); }
        }
    });
    if constexpr (Core::HasSanitize<T>) { T::Sanitize(shape); }
}

static Assets::ProceduralParams MakeProceduralParams(const Call& call, size_t index)
{
    Assets::ProceduralParams params;
    [&]<size_t... I>(std::index_sequence<I...>) {
        ((I == index ? (void) params.emplace<I>() : (void) 0), ...);
    }(std::make_index_sequence<std::variant_size_v<Assets::ProceduralParams>>{});
    std::visit([&call](auto& shape) {
        if constexpr (Core::Reflected<std::decay_t<decltype(shape)>>) { ReadProceduralFields(call, shape); }
    }, params);
    return params;
}

static ToolResult SpawnEntity(Engine::EngineContext* ctx, Engine::EngineState* state, Call& call)
{
    Engine::SystemRegistry registry{state->registry, Engine::AccessSet::EXCLUSIVE, nullptr, "MCP/spawn_entity"};
    const char* prefab = call.GetString("prefab", "");
    const char* model = call.GetString("model", "");
    const char* procedural = call.GetString("procedural", "");
    if ((*prefab != '\0') + (*model != '\0') + (*procedural != '\0') > 1) {
        call.SetError("Give only one of prefab, model or procedural");
        return ToolResult::Error;
    }
    const Vec3 position{static_cast<float>(call.GetFloat("x", 0.0)), static_cast<float>(call.GetFloat("y", 0.0)), static_cast<float>(call.GetFloat("z", 0.0))};

    entt::entity parent = entt::null;
    if (call.HasArg("parentStableId")) {
        parent = FindByStableIdArg(state, call, "parentStableId", registry);
        if (parent == entt::null) {
            call.SetError("parentStableId does not name a live entity");
            return ToolResult::Error;
        }
    }

    entt::entity entity = entt::null;
    if (*prefab) {
        StringID prefabId{};
        if (!ResolvePrefabArg(ctx, state, registry, prefab, prefabId)) {
            call.SetError("Unknown prefab; pass a name or the hex id from query_assets type=prefab");
            return ToolResult::Error;
        }
        entity = Engine::SpawnPrefab(ctx, state, registry, prefabId, position);
    }
    else if (*model) {
        Assets::ModelID modelId{};
        Assets::SkinnedModelID skinnedId{};
        if (ResolveModelArg(ctx, state, registry, model, modelId)) {
            const auto spawned = Engine::SpawnModel(ctx, state, registry, modelId, position);
            entity = spawned.IsEmpty() ? entt::null : spawned[0];
        }
        else if (ResolveSkinnedModelArg(registry, model, skinnedId)) {
            entity = Engine::CreateSceneEntity(state, registry);
            registry.GetMut<Component::TransformComponent>(entity).translation = position;
            registry.Add<Component::SkinnedMeshComponent>(entity, Component::SkinnedMeshComponent{.modelId = skinnedId});
        }
        else {
            call.SetError("Unknown model; pass a name or the hex id from query_assets type=model or skinned_model");
            return ToolResult::Error;
        }
    }
    else if (*procedural) {
        const size_t shape = FindProceduralShape(procedural);
        if (shape == 0) {
            call.SetError("Unknown procedural shape; use a name from the Procedural Mesh Shape list, e.g. Tube");
            return ToolResult::Error;
        }
        entity = Engine::CreateSceneEntity(state, registry);
        registry.GetMut<Component::TransformComponent>(entity).translation = position;
        registry.Add<Component::ProceduralMeshComponent>(entity, Component::ProceduralMeshComponent{.params = MakeProceduralParams(call, shape)});
    }
    else {
        entity = Engine::CreateSceneEntity(state, registry);
        registry.GetMut<Component::TransformComponent>(entity).translation = position;
    }

    if (entity == entt::null || !registry.Valid(entity)) {
        call.SetError("Spawn failed; see the engine log");
        return ToolResult::Error;
    }

    const char* name = call.GetString("name", "");
    if (*name) {
        registry.GetOrAdd<Component::NameComponent>(entity).name = Core::InlineString<128>(std::string_view(name));
    }
    if (call.HasArg("scaleX") || call.HasArg("scaleY") || call.HasArg("scaleZ")) {
        auto& transform = registry.GetMut<Component::TransformComponent>(entity);
        transform.scale = Vec3(static_cast<float>(call.GetFloat("scaleX", transform.scale.x)), static_cast<float>(call.GetFloat("scaleY", transform.scale.y)),
                               static_cast<float>(call.GetFloat("scaleZ", transform.scale.z)));
        registry.Set<Component::DirtyTransformRequest>(entity);
    }
    if (parent != entt::null) {
        Engine::SetParent(state, entity, parent, registry);
    }

    WriteEntityDetail(ctx, state, registry, call, entity);
    return ToolResult::Complete;
}

void RegisterMCPTools(Engine::EngineState* state)
{
    using Engine::MCP::RegisterTool;

    RegisterTool(state, {
        .id = "exec_console_command"_sid,
        .name = "exec_console_command",
        .description = "Runs one line in the in-game developer console exactly as if typed, and returns the lines it printed. Use list_console_commands to discover commands.",
        .inputSchemaJson = R"({"type":"object","required":["command"],"properties":{"command":{"type":"string","description":"Full command line, e.g. `echo hi`"}}})",
        .invoke = &ExecConsoleCommand,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "list_console_commands"_sid,
        .name = "list_console_commands",
        .description = "Names and help text of every registered console command, optionally narrowed by name prefix.",
        .inputSchemaJson = R"({"type":"object","properties":{"prefix":{"type":"string"}}})",
        .invoke = &ListConsoleCommands,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "get_entity"_sid,
        .name = "get_entity",
        .description = "Full detail for one entity by stable id: name, scene, local and world transform, parent, component names, and for a physics body its motion type, "
                       "awake state, velocities and every body within 1 cm of it (contacts, distinct sub-shapes touched, deepest penetration).",
        .inputSchemaJson = R"({"type":"object","required":["stableId"],"properties":{"stableId":{"type":"string","description":"16 hex digits from query_scene"}}})",
        .invoke = &GetEntity,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "find_entities"_sid,
        .name = "find_entities",
        .description = "Entities whose name contains a substring (case-insensitive), with the same detail as get_entity.",
        .inputSchemaJson = R"({"type":"object","properties":{"nameContains":{"type":"string"},"limit":{"type":"integer","default":20,"minimum":1,"maximum":200}}})",
        .invoke = &FindEntities,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "find_overlaps"_sid,
        .name = "find_overlaps",
        .description = "Physics bodies interpenetrating deeper than minDepth, static pairs included: each body whose name contains the substring is tested against "
                       "the whole world. A pair whose both names match is listed once. Render-only meshes are not covered.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "nameContains":{"type":"string","description":"Case-insensitive substring; empty tests every body"},
            "minDepth":{"type":"number","default":0.02},
            "limit":{"type":"integer","default":500,"minimum":1,"maximum":5000}}})",
        .invoke = &FindOverlaps,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "list_entities"_sid,
        .name = "list_entities",
        .description = "Bulk scene survey in one call: every named entity's stable id, name, parent, world transform, authored material and, for a physics body, motion type, "
                       "object layer and world bounds. No touching query, so it stays cheap for thousands of entities. Narrow by name substring and by a world box, "
                       "which matches body bounds, or the world position for an entity without a body.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "nameContains":{"type":"string","description":"Case-insensitive substring"},
            "boundsMin":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"World box min; give with boundsMax"},
            "boundsMax":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
            "includeComponents":{"type":"boolean","default":false},
            "offset":{"type":"integer","default":0,"minimum":0},
            "limit":{"type":"integer","default":1000,"minimum":1,"maximum":10000}}})",
        .invoke = &ListEntities,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });

    RegisterTool(state, {
        .id = "spawn_entity"_sid,
        .name = "spawn_entity",
        .description = "Spawns into the current scene: a prefab, a whole model, a procedural mesh, or an empty entity when none is given. Returns the new entity's detail immediately; meshes and physics stream in over later frames, so poll get_engine_status.settled.",
        .inputSchemaJson = R"({"type":"object","properties":{
            "prefab":{"type":"string","description":"Prefab name or hex id"},
            "model":{"type":"string","description":"Model name or hex id"},
            "procedural":{"type":"string","description":"Procedural shape as named in the editor Shape list (case and spaces ignored), e.g. Tube, Box, Coffered Slab"},
            "params":{"type":"object","description":"Procedural shape fields by their scene-file key, e.g. {\"linkCount\":64}; numbers and bools only, omitted fields keep defaults"},
            "scaleX":{"type":"number"},"scaleY":{"type":"number"},"scaleZ":{"type":"number"},
            "name":{"type":"string","description":"Override the entity name"},
            "x":{"type":"number","default":0},"y":{"type":"number","default":0},"z":{"type":"number","default":0},
            "parentStableId":{"type":"string","description":"Parent under this entity, keeping world pose"}}})",
        .invoke = &SpawnEntity,
        .origin = Engine::Origin::Game,
        .bNeedsDrain = true,
    });
}
} // Game
