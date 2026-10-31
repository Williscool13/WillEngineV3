//
// Created by William on 2026-11-01.
//

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_test_macros.hpp>
#include <enkiTS/src/TaskScheduler.h>
#include <fmt/format.h>

#include "core/memory/dirty_bits.h"
#include "core/memory/tlsf_allocator.h"
#include "core/memory/virtual_memory_manager.h"
#include "engine/include/engine_context.h"
#include "engine/systems/system_graph.h"
#include "platform/virtual_memory.h"

static std::atomic<uint32_t> gRangeFailures{0};

#define RANGE_CHECK(condition, ...) \
    do { \
        if (!(condition) && gRangeFailures.fetch_add(1, std::memory_order_relaxed) < 10) { \
            fmt::print(stderr, "FAILED {}: {}\n", #condition, fmt::format(__VA_ARGS__)); \
        } \
    } while (0)

struct RangeMarker
{
    static constexpr const char* COMPONENT_NAME = "RangeMarker";
    uint32_t item;
};

struct ApplyOrder
{
    std::vector<uint32_t>* seen;
    uint32_t item;
};

static void RecordApply(Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry&, const ApplyOrder& payload)
{
    payload.seen->push_back(payload.item);
}

TEST_CASE("stress: concurrent dirty marks are never lost", "[.stress][parallel_for]")
{
    gRangeFailures = 0;

    constexpr size_t TLSF_BYTES = 16ull * 1024 * 1024;
    const auto tlsfPool = std::make_unique<char[]>(TLSF_BYTES);
    Core::TlsfAllocator allocator;
    allocator.Init(tlsfPool.get(), TLSF_BYTES, true, "dirty-bits");

    enki::TaskScheduler scheduler;
    enki::TaskSchedulerConfig config;
    config.numTaskThreadsToCreate = 15;
    scheduler.Initialize(config);

    constexpr uint32_t SLOTS = 1 << 18;
    constexpr uint32_t SETS = 3;
    Core::DirtyBits bits;
    bits.Init(SLOTS, SETS, &allocator, Core::AllocTag::Unknown);

    const char* seconds = std::getenv("WILL_STRESS_SECONDS");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds != nullptr ? std::atoi(seconds) : 3);
    uint64_t rounds = 0;
    while (std::chrono::steady_clock::now() < deadline && gRangeFailures.load() == 0) {
        enki::TaskSet task(16, [&](enki::TaskSetPartition partition, uint32_t) {
            for (uint32_t t = partition.start; t < partition.end; ++t) {
                for (uint32_t slot = t; slot < SLOTS; slot += 16) { bits.MarkConcurrent(slot); }
            }
        });
        task.m_MinRange = 1;
        scheduler.AddTaskSetToPipe(&task);
        scheduler.WaitforTask(&task);

        for (uint32_t set = 0; set < SETS; ++set) {
            uint32_t marked = 0;
            bits.Drain(set, SLOTS, [&](uint32_t, uint32_t count) { marked += count; });
            RANGE_CHECK(marked == SLOTS, "set {} kept {} of {} marks in round {}", set, marked, SLOTS, rounds);
        }
        ++rounds;
    }

    scheduler.WaitforAllAndShutdown();
    INFO("rounds " << rounds);
    CHECK(rounds > 0);
    CHECK(gRangeFailures.load() == 0);
}

TEST_CASE("stress: ParallelFor covers every item once and applies commands in range order", "[.stress][parallel_for]")
{
    gRangeFailures = 0;

    constexpr size_t TLSF_BYTES = 256ull * 1024 * 1024;
    const auto tlsfPool = std::make_unique<char[]>(TLSF_BYTES);
    Core::TlsfAllocator allocator;
    allocator.Init(tlsfPool.get(), TLSF_BYTES, true, "parallel-for");

    enki::TaskScheduler scheduler;
    enki::TaskSchedulerConfig config;
    config.numTaskThreadsToCreate = 15;
    scheduler.Initialize(config);

    Core::VirtualMemoryManager vm;
    vm.Init(Platform::GetVirtualMemoryOps());

    auto ctx = std::make_unique<Engine::EngineContext>();
    ctx->scheduler = &scheduler;
    ctx->gameplayArena = Core::VirtualArena(vm, 64ull * 1024 * 1024, Core::AllocTag::ECS, "wave");

    Engine::SystemGraph graph;
    graph.SetScheduler(&scheduler);
    graph.SetAllocator(&allocator);
    graph.SetWaveArena(&ctx->gameplayArena.Get());
    ctx->systemGraph = &graph;

    Engine::Registry storage;
    storage.Bind(nullptr, ctx.get());
    storage.CreateModulePools();

    Engine::SystemRegistry exclusive{storage, Engine::AccessSet::EXCLUSIVE, nullptr, "setup"};
    const Engine::AccessSet access = Engine::Access<Engine::Writes<RangeMarker>>();

    std::mt19937 rng{Catch::getSeed()};
    uint64_t rounds = 0;
    uint64_t dispatched = 0;
    const char* seconds = std::getenv("WILL_STRESS_SECONDS");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds != nullptr ? std::atoi(seconds) : 3);
    std::vector<entt::entity> entities;
    std::vector<uint32_t> applied;
    while (std::chrono::steady_clock::now() < deadline) {
        const uint32_t count = 1 + rng() % (rng() % 4 == 0 ? 60000 : 3000);
        const uint32_t minRange = 1 + rng() % 512;
        const uint32_t destroyEvery = rng() % 3 == 0 ? 7 : 0;
        const bool bNest = rng() % 4 == 0;
        const bool bKeepBuffersClaimed = rng() % 8 == 0;
        graph.SetAlwaysParallel(rng() % 2 == 0);

        entities.resize(count);
        for (entt::entity& entity : entities) { entity = exclusive.Create(); }
        const auto hits = std::make_unique<std::atomic<uint32_t>[]>(count);

        Engine::DeferredCommands commands;
        commands.Init(&allocator);
        Engine::SystemRegistry registry{storage, access, &commands, "ParallelForStress"};

        applied.clear();
        constexpr uint32_t BEFORE = 0xFFFFFFFE;
        constexpr uint32_t AFTER = 0xFFFFFFFF;
        registry.RunExclusive<&RecordApply>(ApplyOrder{&applied, BEFORE});
        std::atomic<uint32_t> ranges{0};
        registry.ParallelFor(count, minRange, [&](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& range, const Engine::ParallelRange& items) {
            ranges.fetch_add(1, std::memory_order_relaxed);
            RANGE_CHECK(items.begin < items.end && items.end <= count, "range [{}, {}) of {}", items.begin, items.end, count);
            for (uint32_t i = items.begin; i < items.end; ++i) {
                const uint32_t previous = hits[i].fetch_add(1, std::memory_order_relaxed);
                RANGE_CHECK(previous == 0, "item {} of {} ran {} times", i, count, previous + 1);
                range.Set<RangeMarker>(entities[i], RangeMarker{i});
                if (destroyEvery != 0 && i % destroyEvery == 0) { range.Destroy(entities[i]); }
                range.RunExclusive<&RecordApply>(ApplyOrder{&applied, i});
            }
            if (bNest) {
                std::atomic<uint32_t> inner{0};
                range.ParallelFor(64, 4, [&](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry&, const Engine::ParallelRange& nested) {
                    inner.fetch_add(nested.end - nested.begin, std::memory_order_relaxed);
                });
                RANGE_CHECK(inner.load() == 64, "nested ParallelFor covered {} of 64", inner.load());
            }
        });
        registry.RunExclusive<&RecordApply>(ApplyOrder{&applied, AFTER});
        dispatched += ranges.load() > 1 ? 1 : 0;

        for (uint32_t i = 0; i < count; ++i) { RANGE_CHECK(hits[i].load() == 1, "item {} of {} ran {} times", i, count, hits[i].load()); }

        Engine::DeferredCommands* buffers[] = {&commands};
        Engine::ApplyDeferredCommands(storage, buffers, 1);

        RANGE_CHECK(applied.size() == count + 2, "{} records applied for {} items", applied.size(), count);
        RANGE_CHECK(!applied.empty() && applied.front() == BEFORE, "records from before the ParallelFor did not apply first");
        RANGE_CHECK(!applied.empty() && applied.back() == AFTER, "records from after the ParallelFor did not apply last");
        for (size_t i = 1; i + 1 < applied.size(); ++i) { RANGE_CHECK(applied[i] == i - 1, "record {} applied as item {}", i - 1, applied[i]); }

        std::atomic<uint32_t> visited{0};
        const auto view = registry.View<RangeMarker>();
        const uint32_t alive = destroyEvery == 0 ? count : count - (count + destroyEvery - 1) / destroyEvery;
        registry.ParallelForEach(view, minRange, [&](Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry& range, entt::entity entity) {
            RANGE_CHECK(range.TryGet<RangeMarker>(entity) != nullptr, "ParallelForEach got an entity outside the view");
            visited.fetch_add(1, std::memory_order_relaxed);
        });
        RANGE_CHECK(visited.load() == alive, "ParallelForEach visited {} of {}", visited.load(), alive);

        for (uint32_t i = 0; i < count; ++i) {
            const bool bDestroyed = destroyEvery != 0 && i % destroyEvery == 0;
            RANGE_CHECK(exclusive.Valid(entities[i]) != bDestroyed, "item {} destroyed {} expected {}", i, !bDestroyed, bDestroyed);
            if (bDestroyed) { continue; }
            const RangeMarker* marker = exclusive.TryGet<RangeMarker>(entities[i]);
            RANGE_CHECK(marker != nullptr && marker->item == i, "item {} lost its Set", i);
            exclusive.Destroy(entities[i]);
        }

        if (!bKeepBuffersClaimed) {
            auto* scratch = ctx->gameplayArena.Get().AllocArray<uint8_t>(64);
            scratch[0] = 1;
            graph.EndWave();
            RANGE_CHECK(ctx->gameplayArena.Get().GetUsed() == 0, "EndWave left {} bytes in the arena", ctx->gameplayArena.Get().GetUsed());
#if WILL_ACCESS_CHECK
            RANGE_CHECK(scratch[0] == 0xCD, "EndWave did not poison the arena");
#endif
        }
        RANGE_CHECK(gRangeFailures.load() == 0, "round {}", rounds);
        ++rounds;
        if (gRangeFailures.load() != 0) { break; }
    }
    graph.EndWave();

    scheduler.WaitforAllAndShutdown();
    INFO("rounds " << rounds << ", dispatched " << dispatched);
    CHECK(rounds > 0);
    CHECK(dispatched > 0);
    CHECK(gRangeFailures.load() == 0);
}
