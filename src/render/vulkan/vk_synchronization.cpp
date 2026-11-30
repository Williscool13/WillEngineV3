//
// Created by William on 2025-10-10.
//

#include "vk_synchronization.h"

#include "vk_context.h"
#include "vk_helpers.h"
#include "vk_utils.h"

namespace Render
{
RenderSynchronization::RenderSynchronization(VulkanContext* context)
    : context(context)
{}

RenderSynchronization::~RenderSynchronization()
{
    if (context && commandPool != VK_NULL_HANDLE) {
        // Command buffer is freed when pool is destroyed.
        vkDestroyCommandPool(context->device, commandPool, context->HostAllocCallbacks());
        vkDestroyCommandPool(context->device, asyncComputeCommandPool, context->HostAllocCallbacks());
        vkDestroyFence(context->device, renderFence, context->HostAllocCallbacks());
        vkDestroySemaphore(context->device, swapchainSemaphore, context->HostAllocCallbacks());
    }
}

RenderSynchronization::RenderSynchronization(RenderSynchronization&& other) noexcept
{
    context = other.context;
    commandPool = other.commandPool;
    asyncComputeCommandPool = other.asyncComputeCommandPool;
    preCutCommandBuffer = other.preCutCommandBuffer;
    commandBuffer = other.commandBuffer;
    asyncComputeCommandBuffer = other.asyncComputeCommandBuffer;
    uniformUploadCommandBuffer = other.uniformUploadCommandBuffer;
    presentCommandBuffer = other.presentCommandBuffer;
    renderFence = other.renderFence;
    swapchainSemaphore = other.swapchainSemaphore;

    other.context = nullptr;
    other.commandPool = VK_NULL_HANDLE;
    other.asyncComputeCommandPool = VK_NULL_HANDLE;
    other.preCutCommandBuffer = VK_NULL_HANDLE;
    other.commandBuffer = VK_NULL_HANDLE;
    other.asyncComputeCommandBuffer = VK_NULL_HANDLE;
    other.uniformUploadCommandBuffer = VK_NULL_HANDLE;
    other.presentCommandBuffer = VK_NULL_HANDLE;
    other.renderFence = VK_NULL_HANDLE;
    other.swapchainSemaphore = VK_NULL_HANDLE;
}

RenderSynchronization& RenderSynchronization::operator=(RenderSynchronization&& other) noexcept
{
    if (this != &other) {
        if (context && commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(context->device, commandPool, context->HostAllocCallbacks());
            vkDestroyCommandPool(context->device, asyncComputeCommandPool, context->HostAllocCallbacks());
            vkDestroyFence(context->device, renderFence, context->HostAllocCallbacks());
            vkDestroySemaphore(context->device, swapchainSemaphore, context->HostAllocCallbacks());
        }

        context = other.context;
        commandPool = other.commandPool;
        asyncComputeCommandPool = other.asyncComputeCommandPool;
        preCutCommandBuffer = other.preCutCommandBuffer;
        commandBuffer = other.commandBuffer;
        asyncComputeCommandBuffer = other.asyncComputeCommandBuffer;
        uniformUploadCommandBuffer = other.uniformUploadCommandBuffer;
        presentCommandBuffer = other.presentCommandBuffer;
        renderFence = other.renderFence;
        swapchainSemaphore = other.swapchainSemaphore;

        other.context = nullptr;
        other.commandPool = VK_NULL_HANDLE;
        other.asyncComputeCommandPool = VK_NULL_HANDLE;
        other.preCutCommandBuffer = VK_NULL_HANDLE;
        other.commandBuffer = VK_NULL_HANDLE;
        other.asyncComputeCommandBuffer = VK_NULL_HANDLE;
        other.uniformUploadCommandBuffer = VK_NULL_HANDLE;
        other.presentCommandBuffer = VK_NULL_HANDLE;
        other.renderFence = VK_NULL_HANDLE;
        other.swapchainSemaphore = VK_NULL_HANDLE;
    }
    return *this;
}

void RenderSynchronization::Initialize()
{
    VkCommandPoolCreateInfo commandPoolCreateInfo = VkHelpers::CommandPoolCreateInfo(context->graphicsQueueFamily);
    VK_CHECK(vkCreateCommandPool(context->device, &commandPoolCreateInfo, context->HostAllocCallbacks(), &commandPool));

    if (context->computeQueue != VK_NULL_HANDLE) {
        VkCommandPoolCreateInfo asyncPoolCreateInfo = VkHelpers::CommandPoolCreateInfo(context->computeQueueFamily);
        VK_CHECK(vkCreateCommandPool(context->device, &asyncPoolCreateInfo, context->HostAllocCallbacks(), &asyncComputeCommandPool));

        VkCommandBufferAllocateInfo commandBufferAllocateInfo = VkHelpers::CommandBufferAllocateInfo(3, commandPool);
        VkCommandBuffer commandBuffers[3]{};
        VK_CHECK(vkAllocateCommandBuffers(context->device, &commandBufferAllocateInfo, commandBuffers));
        commandBuffer = commandBuffers[0];
        presentCommandBuffer = commandBuffers[1];
        preCutCommandBuffer = commandBuffers[2];
        VkCommandBufferAllocateInfo asyncAllocateInfo = VkHelpers::CommandBufferAllocateInfo(2, asyncComputeCommandPool);
        VkCommandBuffer asyncCommandBuffers[2]{};
        VK_CHECK(vkAllocateCommandBuffers(context->device, &asyncAllocateInfo, asyncCommandBuffers));
        asyncComputeCommandBuffer = asyncCommandBuffers[0];
        uniformUploadCommandBuffer = asyncCommandBuffers[1];
    }
    else {
        VkCommandBufferAllocateInfo commandBufferAllocateInfo = VkHelpers::CommandBufferAllocateInfo(5, commandPool);
        VkCommandBuffer commandBuffers[5]{};
        VK_CHECK(vkAllocateCommandBuffers(context->device, &commandBufferAllocateInfo, commandBuffers));
        commandBuffer = commandBuffers[0];
        asyncComputeCommandBuffer = commandBuffers[1];
        presentCommandBuffer = commandBuffers[2];
        preCutCommandBuffer = commandBuffers[3];
        uniformUploadCommandBuffer = commandBuffers[4];
    }

    const VkFenceCreateInfo fenceCreateInfo = VkHelpers::FenceCreateInfo();
    const VkSemaphoreCreateInfo semaphoreCreateInfo = VkHelpers::SemaphoreCreateInfo();
    VK_CHECK(vkCreateFence(context->device, &fenceCreateInfo, context->HostAllocCallbacks(), &renderFence));
    VK_CHECK(vkCreateSemaphore(context->device, &semaphoreCreateInfo, context->HostAllocCallbacks(), &swapchainSemaphore));
}

void RenderSynchronization::RecreateSynchronization()
{
    vkDestroyFence(context->device, renderFence, context->HostAllocCallbacks());
    vkDestroySemaphore(context->device, swapchainSemaphore, context->HostAllocCallbacks());

    const VkFenceCreateInfo fenceCreateInfo = VkHelpers::FenceCreateInfo();
    const VkSemaphoreCreateInfo semaphoreCreateInfo = VkHelpers::SemaphoreCreateInfo();
    VK_CHECK(vkCreateFence(context->device, &fenceCreateInfo, context->HostAllocCallbacks(), &renderFence));
    VK_CHECK(vkCreateSemaphore(context->device, &semaphoreCreateInfo, context->HostAllocCallbacks(), &swapchainSemaphore));
}
} // Renderer
