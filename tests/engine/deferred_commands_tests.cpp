//
// Created by William on 2026-11-13.
//

#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "core/memory/tlsf_allocator.h"
#include "engine/include/engine_context.h"
#include "engine/systems/system_graph.h"

struct DeferredMarker
{
    static constexpr const char* COMPONENT_NAME = "DeferredMarker";
    uint32_t value{7};
};

TEST_CASE("deferred removes apply before sets", "[deferred_commands]")
{
    constexpr size_t TLSF_BYTES = 4ull * 1024 * 1024;
    const auto tlsfPool = std::make_unique<char[]>(TLSF_BYTES);
    Core::TlsfAllocator allocator;
    allocator.Init(tlsfPool.get(), TLSF_BYTES, false, "deferred-commands");

    auto ctx = std::make_unique<Engine::EngineContext>();
    Engine::Registry storage;
    storage.Bind(nullptr, ctx.get());
    storage.CreateModulePools();

    Engine::SystemRegistry exclusive{storage, Engine::AccessSet::EXCLUSIVE, nullptr, "setup"};
    const entt::entity a = exclusive.Create();
    const entt::entity b = exclusive.Create();
    exclusive.Set<DeferredMarker>(b, DeferredMarker{1});

    const Engine::AccessSet access = Engine::Access<Engine::DeferredWrites<DeferredMarker>>();
    Engine::DeferredCommands setter;
    setter.Init(&allocator);
    Engine::DeferredCommands remover;
    remover.Init(&allocator);
    Engine::SystemRegistry first{storage, access, &setter, "Setter"};
    Engine::SystemRegistry second{storage, access, &remover, "Remover"};

    first.Set<DeferredMarker>(a, DeferredMarker{2});
    first.Set<DeferredMarker>(b, DeferredMarker{3});
    second.Remove<DeferredMarker>(a);
    second.ClearDeferred<DeferredMarker>();

    Engine::DeferredCommands* buffers[] = {&setter, &remover};
    Engine::ApplyDeferredCommands(storage, buffers, 2);

    REQUIRE(exclusive.TryGet<DeferredMarker>(a) != nullptr);
    CHECK(exclusive.Get<DeferredMarker>(a).value == 2);
    REQUIRE(exclusive.TryGet<DeferredMarker>(b) != nullptr);
    CHECK(exclusive.Get<DeferredMarker>(b).value == 3);
}
