//
// Created by William on 2026-09-05.
//

#ifndef WILL_ENGINE_COMMAND_QUEUE_H
#define WILL_ENGINE_COMMAND_QUEUE_H

#include <entt/entt.hpp>

#include "core/containers/vector.h"
#include "assets/asset_manager_types.h"
#include "physics/constraint_handle.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;

enum class CommandType : uint32_t
{
        None,
    PhysicsBodyConstruct,
    PhysicsBodyRemove,
    ColliderRelease,
    BodyDestroy,
    ConstraintDestroy,
    MeshRelease,
    AreaLightConstruct,
    SphereLightConstruct,
    LightSlotFree,
    DeformSlotFree,
    CubemapRelease,
    FontRelease,
    SkinnedModelRelease,
    ProbeConstruct,
    TextConstruct,
    DestroyEntity,
};

struct MeshReleasePayload
{
    uint32_t rangeOffset;
    uint32_t rangeCount;
    uint32_t modelRangeOffset;
    uint32_t modelRangeCount;
    Assets::StaticModelHandle modelHandle;
    Assets::StaticModelHandle pendingModelHandle;
};

struct Command
{
    CommandType type{CommandType::None};
    entt::entity entity{entt::null};
    union
    {
        uint64_t raw;
        Assets::PhysicsColliderHandle colliderHandle;
        uint32_t bodyId;
        Physics::ConstraintHandle constraint;
        MeshReleasePayload meshRelease;
        uint32_t lightSlot;
        uint32_t deformSlot;
        Assets::CubemapHandle cubemapHandle;
        Assets::FontHandle fontHandle;
        Assets::SkinnedModelHandle skinnedModelHandle;
    } payload{};
};

struct CommandQueue
{
    CommandQueue() = default;

    explicit CommandQueue(Core::TlsfAllocator* allocator)
        : commands(allocator, Core::AllocTag::EngineState)
    {}

    /** Systems push through SystemRegistry::PushCommand. */
    void Push(const Command& command) { commands.PushBack(command); }

    Core::Vector<Command> commands;
};

void PlaybackCommands(EngineContext* ctx, EngineState* state, SystemRegistry& registry);
} // Engine

#endif //WILL_ENGINE_COMMAND_QUEUE_H
