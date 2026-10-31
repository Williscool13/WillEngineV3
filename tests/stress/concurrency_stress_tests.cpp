//
// Created by William on 2026-10-31.
//

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <random>
#include <thread>

#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include "core/containers/concurrent_id_map.h"
#include "core/containers/concurrent_slot_pool.h"
#include "core/memory/lock_free_handle_allocator.h"
#include "core/memory/virtual_memory_manager.h"
#include "engine/asset_pool.h"
#include "platform/virtual_memory.h"

/** Hidden from the default run. scripts/stress/run_stress.py runs them by tag and sets the budget through WILL_STRESS_SECONDS. */
static constexpr uint32_t THREAD_COUNT = 16;

static std::atomic<uint32_t> gFailures{0};

/** Catch assertions are not thread safe, so workers count failures and the test checks the total after joining. */
#define STRESS_CHECK(condition, ...) \
    do { \
        if (!(condition) && gFailures.fetch_add(1, std::memory_order_relaxed) < 10) { \
            fmt::print(stderr, "FAILED {}: {}\n", #condition, fmt::format(__VA_ARGS__)); \
        } \
    } while (0)

static std::chrono::steady_clock::time_point Deadline()
{
    const char* seconds = std::getenv("WILL_STRESS_SECONDS");
    return std::chrono::steady_clock::now() + std::chrono::seconds(seconds != nullptr ? std::atoi(seconds) : 3);
}

static bool Before(std::chrono::steady_clock::time_point deadline) { return std::chrono::steady_clock::now() < deadline; }

template<typename F>
static void RunWorkers(F&& worker)
{
    std::thread threads[THREAD_COUNT];
    for (uint32_t t = 0; t < THREAD_COUNT; ++t) {
        threads[t] = std::thread([&worker, t] { worker(t); });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
}

TEST_CASE("stress: handle allocator keeps slots exclusive", "[.stress][handle_allocator]")
{
    gFailures = 0;
    struct Tag {};
    // Fewer slots than threads, so the free list head is always contended.
    static constexpr uint32_t CAPACITY = 8;
    using Handle = Core::Handle<Tag>;
    static Core::LockFreeHandleAllocator<Tag, CAPACITY> allocator;
    static std::atomic<uint32_t> owners[CAPACITY];

    const auto deadline = Deadline();
    const uint32_t seed = Catch::getSeed();
    RunWorkers([&](uint32_t t) {
        std::mt19937 rng(seed + t);
        const uint32_t self = t + 1;
        while (Before(deadline)) {
            const Handle handle = allocator.Add();
            if (!handle.IsValid()) { continue; }
            const uint32_t previous = owners[handle.index].exchange(self, std::memory_order_acq_rel);
            STRESS_CHECK(previous == 0, "slot {} handed to thread {} while thread {} held it", handle.index, self, previous);
            for (uint32_t spin = rng() % 64; spin > 0; --spin) {
                STRESS_CHECK(allocator.IsValid(handle), "slot {} invalid while held", handle.index);
            }
            const uint32_t stillOwner = owners[handle.index].exchange(0, std::memory_order_acq_rel);
            STRESS_CHECK(stillOwner == self, "slot {} changed owner to {} under thread {}", handle.index, stillOwner, self);
            STRESS_CHECK(allocator.Remove(handle), "slot {} failed to release", handle.index);
            STRESS_CHECK(!allocator.IsValid(handle), "slot {} valid after release", handle.index);
        }
    });

    // A corrupted free list loses or repeats slots.
    REQUIRE(allocator.GetCount() == 0);
    Handle handles[CAPACITY];
    bool bSeen[CAPACITY]{};
    for (Handle& handle : handles) {
        handle = allocator.Add();
        REQUIRE(handle.IsValid());
        REQUIRE_FALSE(bSeen[handle.index]);
        bSeen[handle.index] = true;
    }
    REQUIRE_FALSE(allocator.Add().IsValid());
    for (const Handle& handle : handles) {
        allocator.Remove(handle);
    }
    REQUIRE(gFailures == 0);
}

TEST_CASE("stress: slot pool grows to exactly capacity", "[.stress][slot_pool]")
{
    gFailures = 0;
    struct Payload
    {
        uint32_t owner{0};
        char bytes[4000]{};
    };
    struct Tag {};
    static constexpr uint32_t CAPACITY = 256;
    static constexpr uint32_t SHARE = CAPACITY / THREAD_COUNT;
    using Pool = Core::ConcurrentSlotPool<Payload, CAPACITY, Tag>;
    using Handle = Pool::HandleT;

    Core::VirtualMemoryManager vm;
    vm.Init(Platform::GetVirtualMemoryOps());

    const auto deadline = Deadline();
    const uint32_t seed = Catch::getSeed();
    uint32_t round = 0;
    while (Before(deadline)) {
        // Grow only races on a fresh pool. Each thread's share adds up to exactly CAPACITY, so a thread below its share can never be told the pool is full.
        auto pool = std::make_unique<Pool>();
        pool->Init(&vm, Core::AllocTag::Unknown, "slot pool stress");
        const uint32_t roundSeed = seed + round++ * THREAD_COUNT;
        RunWorkers([&](uint32_t t) {
            std::mt19937 rng(roundSeed + t);
            const uint32_t self = t + 1;
            Handle held[SHARE];
            uint32_t heldCount = 0;
            uint32_t removes = 0;
            while (heldCount < SHARE) {
                const Handle handle = pool->Add();
                STRESS_CHECK(handle.IsValid(), "told full while holding {} of a {} share", heldCount, SHARE);
                if (!handle.IsValid()) { return; }
                Payload* payload = pool->Get(handle);
                STRESS_CHECK(payload != nullptr, "slot {} has no payload", handle.index);
                STRESS_CHECK(payload->owner == 0, "slot {} already owned by {}", handle.index, payload->owner);
                payload->owner = self;
                held[heldCount++] = handle;
                // Churn while growing, so the free list sees pushes and Grow together.
                if (removes < SHARE && rng() % 4 == 0) {
                    ++removes;
                    const uint32_t victim = rng() % heldCount;
                    STRESS_CHECK(pool->Get(held[victim])->owner == self, "slot {} changed owner", held[victim].index);
                    STRESS_CHECK(pool->Remove(held[victim]), "slot {} failed to release", held[victim].index);
                    held[victim] = held[--heldCount];
                }
            }
            for (const Handle& handle : held) {
                STRESS_CHECK(pool->Get(handle)->owner == self, "slot {} changed owner", handle.index);
            }
        });
        STRESS_CHECK(pool->Count() == CAPACITY, "count {} of {}", pool->Count(), CAPACITY);
        STRESS_CHECK(!pool->Add().IsValid(), "Add succeeded past capacity");
        uint32_t live = 0;
        pool->ForEach([&live](Handle, const Payload& payload) {
            STRESS_CHECK(payload.owner != 0, "live slot without an owner");
            ++live;
        });
        STRESS_CHECK(live == CAPACITY, "ForEach saw {} of {}", live, CAPACITY);
    }
    REQUIRE(gFailures == 0);
}

TEST_CASE("stress: id map agrees across claims and removes", "[.stress][id_map]")
{
    gFailures = 0;
    static constexpr uint32_t CAPACITY = 4096;
    // 73% load. Keys must look hashed: multiples of the capacity land on all distinct homes and never form a chain for Remove to shift.
    static constexpr uint32_t KEY_COUNT = 3000;
    static Core::ConcurrentIdMap<CAPACITY> map;
    static std::atomic<uint8_t> claimedBy[KEY_COUNT];

    const auto KeyOf = [](uint32_t i) -> uint64_t { return (static_cast<uint64_t>(i) + 1) * 0x9E3779B97F4A7C15ull; };
    const auto ValueOf = [](uint64_t key) -> uint64_t { return key * 31 + 7; };

    const auto deadline = Deadline();
    uint32_t seed = Catch::getSeed();
    while (Before(deadline)) {
        for (std::atomic<uint8_t>& claim : claimedBy) {
            claim.store(map.Find(KeyOf(static_cast<uint32_t>(&claim - claimedBy))) != 0 ? 1 : 0, std::memory_order_relaxed);
        }
        const uint32_t roundSeed = seed;
        RunWorkers([&](uint32_t t) {
            std::mt19937 rng(roundSeed + t);
            for (uint32_t op = 0; op < 4000; ++op) {
                const uint32_t i = rng() % KEY_COUNT;
                const uint64_t key = KeyOf(i);
                if (rng() % 2 == 0) {
                    const auto claim = map.TryClaim(key);
                    STRESS_CHECK(claim.slot != Core::ConcurrentIdMap<CAPACITY>::INVALID_SLOT, "map full");
                    if (claim.bClaimed) {
                        STRESS_CHECK(claimedBy[i].fetch_add(1, std::memory_order_relaxed) == 0, "key {} claimed twice", key);
                        map.Publish(claim.slot, ValueOf(key));
                    }
                }
                else {
                    const uint64_t value = map.Find(key);
                    STRESS_CHECK(value == 0 || value == ValueOf(key), "key {} found {}", key, value);
                }
            }
        });

        // Remove is exclusive. Backward shift must leave every survivor findable.
        std::mt19937 rng(seed);
        uint32_t live = 0;
        for (uint32_t i = 0; i < KEY_COUNT; ++i) {
            const uint64_t key = KeyOf(i);
            const bool bClaimed = claimedBy[i].load(std::memory_order_relaxed) != 0;
            const bool bRemove = rng() % 3 != 0;
            if (bClaimed && bRemove) {
                STRESS_CHECK(map.Remove(key), "key {} failed to remove", key);
                claimedBy[i].store(0, std::memory_order_relaxed);
            }
            else if (!bClaimed) {
                STRESS_CHECK(!map.Remove(key), "absent key {} removed", key);
            }
            else {
                ++live;
            }
        }
        for (uint32_t i = 0; i < KEY_COUNT; ++i) {
            const uint64_t key = KeyOf(i);
            const uint64_t expected = claimedBy[i].load(std::memory_order_relaxed) != 0 ? ValueOf(key) : 0;
            const uint64_t found = map.Find(key);
            STRESS_CHECK(found == expected, "key {} found {} expected {}", key, found, expected);
        }
        STRESS_CHECK(map.Size() == live, "size {} expected {}", map.Size(), live);
        seed += THREAD_COUNT;
    }
    REQUIRE(gFailures == 0);
}

TEST_CASE("stress: asset pool dedupes and reclaims", "[.stress][asset_pool]")
{
    gFailures = 0;
    struct Id
    {
        uint64_t id = 0;
    };
    struct Asset
    {
        uint64_t id{0};
        uint32_t marker{0};
        char payload[4000]{};
    };
    static constexpr uint32_t CAPACITY = 2048;
    static constexpr uint32_t ID_COUNT = 1500;
    static constexpr uint32_t MARKER = 0xC0FFEE;
    static constexpr uint32_t OPS_PER_ROUND = 4000;
    using Pool = Engine::AssetPool<Asset, Id, CAPACITY>;

    Core::VirtualMemoryManager vm;
    vm.Init(Platform::GetVirtualMemoryOps());
    auto pool = std::make_unique<Pool>();
    pool->Init(&vm, Core::AllocTag::Unknown, "asset pool stress");

    static std::atomic<int32_t> creations[ID_COUNT + 1];
    static std::atomic<int64_t> netRefs[ID_COUNT + 1];

    const auto deadline = Deadline();
    const uint32_t seed = Catch::getSeed();
    uint64_t frame = 1;
    uint32_t round = 0;
    while (Before(deadline)) {
        for (std::atomic<int32_t>& creation : creations) { creation.store(0, std::memory_order_relaxed); }
        const uint32_t roundSeed = seed + round * THREAD_COUNT;
        RunWorkers([&](uint32_t t) {
            std::mt19937_64 rng(roundSeed + t);
            auto held = std::make_unique<Core::Handle<Asset>[]>(OPS_PER_ROUND);
            auto heldKeys = std::make_unique<uint64_t[]>(OPS_PER_ROUND);
            uint32_t heldCount = 0;
            for (uint32_t op = 0; op < OPS_PER_ROUND; ++op) {
                const uint64_t key = 1 + rng() % ID_COUNT;
                const auto [handle, asset, bCreated] = pool->Acquire(Id{key}, [&](Asset& a, Core::Handle<Asset>) {
                    a.id = key;
                    a.marker = MARKER;
                    creations[key].fetch_add(1, std::memory_order_relaxed);
                });
                STRESS_CHECK(handle.IsValid(), "acquire of {} failed", key);
                if (!handle.IsValid()) { continue; }
                STRESS_CHECK(asset->id == key && asset->marker == MARKER, "asked for {}, got {}", key, asset->id);
                netRefs[key].fetch_add(1, std::memory_order_relaxed);
                held[heldCount] = handle;
                heldKeys[heldCount++] = key;
                if (rng() % 3 == 0) {
                    const uint32_t victim = static_cast<uint32_t>(rng() % heldCount);
                    STRESS_CHECK(pool->Release(held[victim]), "release of {} failed", heldKeys[victim]);
                    netRefs[heldKeys[victim]].fetch_sub(1, std::memory_order_relaxed);
                    --heldCount;
                    held[victim] = held[heldCount];
                    heldKeys[victim] = heldKeys[heldCount];
                }
            }
            for (uint32_t i = 0; i < heldCount; ++i) {
                pool->Release(held[i]);
                netRefs[heldKeys[i]].fetch_sub(1, std::memory_order_relaxed);
            }
        });

        for (uint32_t k = 1; k <= ID_COUNT; ++k) {
            STRESS_CHECK(creations[k].load(std::memory_order_relaxed) <= 1, "id {} created {} times", k, creations[k].load());
            STRESS_CHECK(netRefs[k].load(std::memory_order_relaxed) == 0, "id {} net refs {}", k, netRefs[k].load());
            const auto handle = pool->Find(Id{k});
            if (handle.IsValid()) {
                STRESS_CHECK(pool->RefCount(handle) == 0, "id {} refcount {}", k, pool->RefCount(handle));
            }
        }

        // Reclaim every other round; the rounds between mix AddRef hits on residents with creations.
        if (round % 2 == 1) {
            pool->KickOffRetires(frame, 3, [](const Asset&) { return true; });
            frame += 3;
            pool->Reclaim(frame, [](Asset& asset, Id id) { STRESS_CHECK(asset.id == id.id, "teardown of {} saw {}", id.id, asset.id); });
            STRESS_CHECK(pool->Count() == 0, "count {} after reclaim", pool->Count());
            for (uint32_t k = 1; k <= ID_COUNT; ++k) {
                STRESS_CHECK(!pool->Contains(Id{k}), "id {} still mapped", k);
            }
        }
        ++frame;
        ++round;
    }
    REQUIRE(gFailures == 0);
}
