//
// Created by William on 2026-04-06.
//

#include "assets/resources/model/model_types.h"

#include "render/resource_manager.h"
#include "render/vulkan/vk_context.h"

namespace Assets
{
void StaticModelData::Reset(Render::ResourceManager* resourceManager)
{
    for (auto& mesh : meshes) {
        for (auto& prim : mesh.primitiveProperties) {
            if (prim.blasHandle != 0) {
                vkDestroyAccelerationStructureKHR(resourceManager->context->device, reinterpret_cast<VkAccelerationStructureKHR>(prim.blasHandle), resourceManager->context->HostAllocCallbacks());
                prim.blasHandle = 0;
            }
            if (prim.blasAllocation.offset != OffsetAllocator::Allocation::NO_SPACE) {
                std::lock_guard lock(resourceManager->blasBufferAllocatorMutex);
                resourceManager->blasBufferAllocator.free(prim.blasAllocation);
            }
            prim.blasAllocation = {};
        }
    }

    meshes.Reset();
    nodes.Reset();
    materials.Reset();
    lodIndices.Reset();
    bLocalLodIndices = false;

    {
        std::lock_guard lock(resourceManager->vertexBufferAllocatorMutex);
        resourceManager->vertexBufferAllocator.free(vertexPositionAllocation);
    }
    {
        std::lock_guard lock(resourceManager->indexBufferAllocatorMutex);
        resourceManager->indexBufferAllocator.free(indexAllocation);
    }
    {
        std::lock_guard lock(resourceManager->meshletVertexBufferAllocatorMutex);
        resourceManager->meshletVertexBufferAllocator.free(meshletVertexAllocation);
    }
    {
        std::lock_guard lock(resourceManager->meshletTriangleBufferAllocatorMutex);
        resourceManager->meshletTriangleBufferAllocator.free(meshletTriangleAllocation);
    }
    {
        std::lock_guard lock(resourceManager->meshletBufferAllocatorMutex);
        resourceManager->meshletBufferAllocator.free(meshletAllocation);
    }
    {
        std::lock_guard lock(resourceManager->primitiveBufferAllocatorMutex);
        resourceManager->primitiveBufferAllocator.free(primitiveAllocation);
    }
    vertexPositionAllocation = {};
    indexAllocation = {};
    meshletVertexAllocation = {};
    meshletTriangleAllocation = {};
    meshletAllocation = {};
    primitiveAllocation = {};
}
}
