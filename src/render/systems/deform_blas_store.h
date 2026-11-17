//
// Created by William on 2026-11-17.
//

#ifndef WILL_ENGINE_DEFORM_BLAS_STORE_H
#define WILL_ENGINE_DEFORM_BLAS_STORE_H

#include <cstdint>

#include <volk.h>

#include "core/containers/heap_array.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/memory/range_allocator.h"
#include "render/interface/render_interface.h"
#include "render/shaders/model_interop.h"
#include "render/vulkan/vk_resources.h"

namespace Render
{
struct VulkanContext;
struct ResourceManager;

/**
 * A slot's first build gets one BLAS; a slot rebuilt while awake gets a ring of RING BLASes it rotates through, and drops back to one after DORMANT_FRAMES without a build.
 */
class DeformBlasStore
{
public:
    struct Build
    {
        VkAccelerationStructureGeometryKHR geometry{};
        VkAccelerationStructureBuildGeometryInfoKHR info{};
        VkAccelerationStructureBuildRangeInfoKHR range{};
    };

    void Init(VulkanContext* context, ResourceManager* resourceManager, Core::TlsfAllocator* alloc);

    void Destroy();

    void Update(Core::Span<const DeformBlasBuild> requests, uint32_t slotCount, uint64_t frame);

    [[nodiscard]] Core::Span<Build> Builds() { return {builds_.Data(), builds_.Size()}; }
    [[nodiscard]] VkDeviceSize GetScratchSize() const { return scratchSize_; }
    [[nodiscard]] Core::Span<const uint64_t> Addresses() const { return {addresses_.Data(), slotCount_}; }
    [[nodiscard]] const AllocatedBuffer& GetBuffer() const { return buffer_; }
    [[nodiscard]] Core::RangeAllocator::Stats GetStats() const { return regions_.GetStats(); }

private:
    static constexpr uint64_t RETIRE_FRAMES = FRAME_BUFFER_COUNT + 2;
    static constexpr uint32_t RING = RETIRE_FRAMES + 1;
    static constexpr uint64_t DORMANT_FRAMES = 60;
    static constexpr VkDeviceSize REGION_UNIT = 256;

    struct Entry
    {
        Core::RangeAllocator::Range region{};
        VkAccelerationStructureKHR handles[RING]{};
        uint64_t addresses[RING]{};
        uint32_t versions{0};
        uint32_t current{0};
        uint32_t triangleCount{0};
        uint32_t vertexCount{0};
        VkDeviceSize scratchSize{0};
        DeformBlasBuild last{};
        uint64_t lastBuildFrame{0};
    };

    struct Retired
    {
        Entry entry{};
        uint64_t frame{0};
    };

    bool Allocate(Entry& entry, const DeformBlasBuild& request, uint32_t versions);

    void Retire(Entry& entry, uint64_t frame);

    void Release(const Entry& entry);

    void QueueBuild(Entry& entry, const DeformBlasBuild& request);

    VulkanContext* context_{};
    ResourceManager* resourceManager_{};
    AllocatedBuffer buffer_{};
    Core::RangeAllocator regions_{};
    Core::HeapArray<Entry> entries_{};
    Core::HeapArray<uint64_t> addresses_{};
    Core::Vector<Retired> retired_{};
    Core::Vector<Build> builds_{};
    VkDeviceSize scratchSize_{0};
    uint32_t slotCount_{0};
    bool bFullLogged_{false};
};
} // Render

#endif //WILL_ENGINE_DEFORM_BLAS_STORE_H
