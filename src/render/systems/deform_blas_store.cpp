//
// Created by William on 2026-11-17.
//

#include "render/systems/deform_blas_store.h"

#include <algorithm>

#include "render/render_config.h"
#include "render/resource_manager.h"
#include "render/vulkan/vk_context.h"
#include "render/vulkan/vk_utils.h"
#include "utils/logging/log.h"

namespace Render
{
static VkAccelerationStructureGeometryKHR TriangleGeometry(const ResourceManager& resourceManager, const DeformBlasBuild& request)
{
    VkAccelerationStructureGeometryKHR geometry{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    auto& triangles = geometry.geometry.triangles;
    triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    triangles.vertexData.deviceAddress = resourceManager.deformVertexPool.address + static_cast<VkDeviceAddress>(request.vertexOffset) * sizeof(DeformedVertex);
    triangles.vertexStride = sizeof(DeformedVertex);
    triangles.maxVertex = request.vertexCount - 1;
    triangles.indexType = VK_INDEX_TYPE_UINT32;
    triangles.indexData.deviceAddress = resourceManager.megaIndexBuffer.address + static_cast<VkDeviceAddress>(request.indexOffset) * sizeof(uint32_t);
    return geometry;
}

static VkAccelerationStructureBuildGeometryInfoKHR BuildInfo(const VkAccelerationStructureGeometryKHR* geometry)
{
    VkAccelerationStructureBuildGeometryInfoKHR info{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = geometry;
    return info;
}

void DeformBlasStore::Init(VulkanContext* context, ResourceManager* resourceManager, Core::TlsfAllocator* alloc)
{
    context_ = context;
    resourceManager_ = resourceManager;

    VkBufferCreateInfo bufferInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    bufferInfo.size = DEFORM_BLAS_BUFFER_SIZE;
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    buffer_ = AllocatedBuffer::CreateAllocatedBufferAligned(context, bufferInfo, allocInfo, REGION_UNIT);
    buffer_.SetDebugName("Deformed BLAS Buffer");

    regions_.Init(static_cast<uint32_t>(DEFORM_BLAS_BUFFER_SIZE / REGION_UNIT), alloc, Core::AllocTag::Render, "DeformBlasRegions");
    entries_ = Core::HeapArray<Entry>(alloc, Core::AllocTag::Render, MAX_DEFORM_SLOTS);
    addresses_ = Core::HeapArray<uint64_t>(alloc, Core::AllocTag::Render, MAX_DEFORM_SLOTS);
    retired_ = Core::Vector<Retired>(alloc, Core::AllocTag::Render);
    builds_ = Core::Vector<Build>(alloc, Core::AllocTag::Render);
}

void DeformBlasStore::Destroy()
{
    if (context_ == nullptr) { return; }
    for (const Retired& retired : retired_) { Release(retired.entry); }
    retired_.Clear();
    for (Entry& entry : entries_) {
        Release(entry);
        entry = {};
    }
    builds_.Clear();
    buffer_ = {};
    context_ = nullptr;
}

void DeformBlasStore::Release(const Entry& entry)
{
    for (uint32_t v = 0; v < entry.versions; ++v) {
        if (entry.handles[v] != VK_NULL_HANDLE) { vkDestroyAccelerationStructureKHR(context_->device, entry.handles[v], context_->HostAllocCallbacks()); }
    }
    if (entry.region.IsValid()) { regions_.Free(entry.region); }
}

void DeformBlasStore::Retire(Entry& entry, uint64_t frame)
{
    if (entry.versions > 0) { retired_.PushBack({.entry = entry, .frame = frame}); }
    entry = {};
}

bool DeformBlasStore::Allocate(Entry& entry, const DeformBlasBuild& request, uint32_t versions)
{
    const VkAccelerationStructureGeometryKHR geometry = TriangleGeometry(*resourceManager_, request);
    const VkAccelerationStructureBuildGeometryInfoKHR info = BuildInfo(&geometry);
    VkAccelerationStructureBuildSizesInfoKHR sizes{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(context_->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &request.triangleCount, &sizes);

    const auto stride = static_cast<uint32_t>((sizes.accelerationStructureSize + REGION_UNIT - 1) / REGION_UNIT);
    const Core::RangeAllocator::Range region = regions_.Allocate(stride * versions);
    if (!region.IsValid()) {
        if (!bFullLogged_) { LOG_WARN(Renderer, "Deformed BLAS buffer full; deformed meshes skip ray tracing until space frees"); }
        bFullLogged_ = true;
        return false;
    }

    entry = {.region = region, .versions = versions, .triangleCount = request.triangleCount, .vertexCount = request.vertexCount, .scratchSize = sizes.buildScratchSize};
    for (uint32_t v = 0; v < versions; ++v) {
        VkAccelerationStructureCreateInfoKHR createInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        createInfo.buffer = buffer_.handle;
        createInfo.offset = static_cast<VkDeviceSize>(region.offset + v * stride) * REGION_UNIT;
        createInfo.size = sizes.accelerationStructureSize;
        createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        VK_CHECK(vkCreateAccelerationStructureKHR(context_->device, &createInfo, context_->HostAllocCallbacks(), &entry.handles[v]));

        VkAccelerationStructureDeviceAddressInfoKHR addressInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addressInfo.accelerationStructure = entry.handles[v];
        entry.addresses[v] = vkGetAccelerationStructureDeviceAddressKHR(context_->device, &addressInfo);
    }
    bFullLogged_ = false;
    return true;
}

void DeformBlasStore::QueueBuild(Entry& entry, const DeformBlasBuild& request)
{
    const VkDeviceSize scratchAlignment = VulkanContext::deviceInfo.accelerationStructureProps.minAccelerationStructureScratchOffsetAlignment;
    Build build{};
    build.geometry = TriangleGeometry(*resourceManager_, request);
    build.info = BuildInfo(&build.geometry);
    build.info.dstAccelerationStructure = entry.handles[entry.current];
    build.info.scratchData.deviceAddress = scratchSize_;
    build.range = {.primitiveCount = request.triangleCount};
    scratchSize_ += (entry.scratchSize + scratchAlignment - 1ull) & ~(scratchAlignment - 1ull);
    builds_.PushBack(build);
    entry.last = request;
}

void DeformBlasStore::Update(Core::Span<const DeformBlasBuild> requests, uint32_t slotCount, uint64_t frame)
{
    while (!retired_.IsEmpty() && frame - retired_[0].frame >= RETIRE_FRAMES) {
        Release(retired_[0].entry);
        retired_.RemoveAt(0);
    }

    slotCount_ = std::min(slotCount, MAX_DEFORM_SLOTS);
    builds_.Clear();
    scratchSize_ = 0;

    for (const DeformBlasBuild& request : requests) {
        if (request.slot >= MAX_DEFORM_SLOTS) { continue; }
        Entry& entry = entries_[request.slot];
        if (request.triangleCount == 0 || request.vertexCount == 0) {
            Retire(entry, frame);
            addresses_[request.slot] = 0;
            continue;
        }

        const bool bSameShape = entry.versions > 0 && entry.triangleCount == request.triangleCount && entry.vertexCount == request.vertexCount;
        if (bSameShape && entry.versions == RING) {
            entry.current = (entry.current + 1) % RING;
        }
        else {
            const uint32_t versions = entry.versions == RING || bSameShape ? RING : 1;
            Retire(entry, frame);
            if (!Allocate(entry, request, versions)) {
                addresses_[request.slot] = 0;
                continue;
            }
        }
        QueueBuild(entry, request);
        entry.lastBuildFrame = frame;
        addresses_[request.slot] = entry.addresses[entry.current];
    }

    for (uint32_t slot = 0; slot < slotCount_; ++slot) {
        Entry& entry = entries_[slot];
        if (entry.versions != RING || frame - entry.lastBuildFrame < DORMANT_FRAMES) { continue; }
        const DeformBlasBuild last = entry.last;
        Retire(entry, frame);
        addresses_[slot] = 0;
        if (!Allocate(entry, last, 1)) { continue; }
        QueueBuild(entry, last);
        entry.lastBuildFrame = frame;
        addresses_[slot] = entry.addresses[entry.current];
    }

    for (Build& build : builds_) { build.info.pGeometries = &build.geometry; }
}
} // Render
