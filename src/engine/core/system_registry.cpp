//
// Created by William on 2026-10-28.
//

#include "system_registry.h"

#include <algorithm>

#include <enkiTS/src/TaskScheduler.h>

#include "engine/engine_api.h"
#include "engine/systems/command_queue.h"
#include "engine/systems/system_graph.h"

namespace Engine
{
void SystemRegistry::ApplyPushCommand(Registry& registry, entt::entity, void* payload)
{
    registry.State()->commandQueue.Push(*static_cast<const Command*>(payload));
}

void SystemRegistry::PushCommand(const Command& command)
{
    CheckNotInRanges();
    if (commands != nullptr) {
        commands->Record(&ApplyPushCommand, command.entity, command);
        return;
    }
    registry.State()->commandQueue.Push(command);
}

struct RangeTask final : enki::ITaskSet
{
    Registry* storage;
    const AccessSet* access;
    DeferredCommands* buffers;
    const char* name;
    void* body;
    void (*thunk)(void*, SystemRegistry&, const ParallelRange&);
    uint32_t count;
    uint32_t rangeCount;

    void ExecuteRange(enki::TaskSetPartition partition, uint32_t) override
    {
        for (uint32_t index = partition.start; index < partition.end; ++index) {
            const auto begin = static_cast<uint32_t>(static_cast<uint64_t>(count) * index / rangeCount);
            const auto end = static_cast<uint32_t>(static_cast<uint64_t>(count) * (index + 1) / rangeCount);
            SystemRegistry range{*storage, *access, &buffers[index], name};
            thunk(body, range, {begin, end, index});
        }
    }
};

uint32_t SystemRegistry::RangeCount(uint32_t count, uint32_t minRange) const
{
    if (access.bExclusive) { return 1; }
    return std::max(Context()->systemGraph->RangeCount(count, minRange), 1u);
}

void SystemRegistry::RunRanges(uint32_t count, uint32_t minRange, RangeThunk thunk, void* body)
{
    if (count == 0) { return; }
#if WILL_ACCESS_CHECK
    if (access.bExclusive) { CheckStructuralAccess(name, "ParallelFor, which needs a declared system"); }
#endif
    EngineContext* ctx = Context();
    const uint32_t rangeCount = access.bExclusive ? 1 : ctx->systemGraph->RangeCount(count, minRange);
    DeferredCommands* buffers = rangeCount > 1 ? ctx->systemGraph->ClaimRangeBuffers(rangeCount) : nullptr;
    if (buffers == nullptr) {
        thunk(body, *this, {0, count, 0});
        return;
    }

    RangeTask task{};
    task.m_SetSize = rangeCount;
    task.storage = &registry;
    task.access = &access;
    task.buffers = buffers;
    task.name = name;
    task.body = body;
    task.thunk = thunk;
    task.count = count;
    task.rangeCount = rangeCount;

#if WILL_ACCESS_CHECK
    bRangesRunning = true;
#endif
    ctx->scheduler->AddTaskSetToPipe(&task);
    ctx->scheduler->WaitforTask(&task, enki::TASK_PRIORITY_HIGH);
#if WILL_ACCESS_CHECK
    bRangesRunning = false;
#endif

    for (uint32_t i = 0; i < rangeCount; ++i) { commands->Splice(buffers[i]); }
}
} // Engine
