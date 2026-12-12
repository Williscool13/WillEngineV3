//
// Created by William on 2025-12-11.
//

#include "vk_swapchain.h"

#include <algorithm>
#include <cstdlib>

#include "vk_config.h"
#include "core/containers/array.h"
#include "vk_context.h"
#include "vk_utils.h"
#include "utils/logging/log.h"
#include "render/interface/render_interface.h"

namespace Render
{
Swapchain::Swapchain(const VulkanContext* context, uint32_t width, uint32_t height) : context(context)
{
    if (!Create(width, height)) {
        LOG_CRITICAL(Renderer, "Could not create the startup swapchain ({}x{}); exiting", width, height);
        std::abort();
    }
    Dump();
}

Swapchain::~Swapchain()
{
    Destroy();
}

void Swapchain::Destroy()
{
    vkDestroySwapchainKHR(context->device, handle, context->HostAllocCallbacks());
    handle = VK_NULL_HANDLE;
    for (VkImageView swapchainImageView : swapchainImageViews) {
        vkDestroyImageView(context->device, swapchainImageView, context->HostAllocCallbacks());
    }
    for (VkSemaphore semaphore : presentSemaphores) {
        vkDestroySemaphore(context->device, semaphore, context->HostAllocCallbacks());
    }
    swapchainImages.Clear();
    swapchainImageViews.Clear();
    presentSemaphores.Clear();
    lastPresentId = 0;
}

bool Swapchain::Create(uint32_t width, uint32_t height)
{
    VkSurfaceCapabilitiesKHR caps;
    const VkResult capsResult = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(context->physicalDevice, context->surface, &caps);
    if (capsResult != VK_SUCCESS) {
        LOG_ERROR(Renderer, "Failed to query surface capabilities: {}", string_VkResult(capsResult));
        return false;
    }

    // Select format
    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(context->physicalDevice, context->surface, &formatCount, nullptr);
    if (formatCount == 0) {
        LOG_ERROR(Renderer, "Surface reports no formats");
        return false;
    }
    assert(formatCount <= 64);
    Core::Array<VkSurfaceFormatKHR, 64> formats;
    vkGetPhysicalDeviceSurfaceFormatsKHR(context->physicalDevice, context->surface, &formatCount, formats.Data());

    const VkSurfaceFormatKHR desired = ENABLE_HDR
                                           ? VkSurfaceFormatKHR{SWAPCHAIN_HDR_FORMAT, SWAPCHAIN_HDR_COLORSPACE}
                                           : VkSurfaceFormatKHR{SWAPCHAIN_SDR_FORMAT, SWAPCHAIN_SDR_COLORSPACE};
    const VkSurfaceFormatKHR fallback{SWAPCHAIN_SDR_FORMAT, SWAPCHAIN_SDR_COLORSPACE};

    VkSurfaceFormatKHR selectedFormat = formats[0];
    for (uint32_t i = 0; i < formatCount; i++) {
        if (formats[i].format == desired.format && formats[i].colorSpace == desired.colorSpace) {
            selectedFormat = formats[i];
            break;
        }
        if (formats[i].format == fallback.format && formats[i].colorSpace == fallback.colorSpace) {
            selectedFormat = formats[i];
        }
    }

    uint32_t presentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(context->physicalDevice, context->surface, &presentModeCount, nullptr);
    assert(presentModeCount <= 8);
    Core::Array<VkPresentModeKHR, 8> presentModes;
    vkGetPhysicalDeviceSurfacePresentModesKHR(context->physicalDevice, context->surface, &presentModeCount, presentModes.Data());

    VkPresentModeKHR selectedPresentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (uint32_t i = 0; i < presentModeCount; i++) {
        if (bVsync) {
            if (context->bFifoLatestReadyEnabled && presentModes[i] == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR) {
                selectedPresentMode = VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
                break;
            }
            continue;
        }
        if (presentModes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) {
            selectedPresentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            break;
        }
        if (presentModes[i] == VK_PRESENT_MODE_MAILBOX_KHR) { selectedPresentMode = VK_PRESENT_MODE_MAILBOX_KHR; }
    }
    LOG_INFO(Renderer, "Swapchain present mode: {}", string_VkPresentModeKHR(selectedPresentMode));
    presentMode = selectedPresentMode;

    // Determine extent
    VkExtent2D selectedExtent;
    if (caps.currentExtent.width != UINT32_MAX) {
        selectedExtent = caps.currentExtent;
    }
    else {
        selectedExtent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        selectedExtent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    uint32_t selectedImageCount = std::max(caps.minImageCount, Render::FRAME_BUFFER_COUNT + SWAPCHAIN_EXTRA_IMAGES);
    if (caps.maxImageCount > 0) {
        selectedImageCount = std::min(selectedImageCount, caps.maxImageCount);
    }

    assert(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    assert(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);

    VkSwapchainCreateInfoKHR createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    if (context->presentWaitMode == PresentWaitMode::V2) {
        createInfo.flags = VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR | VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR;
    }
    createInfo.surface = context->surface;
    createInfo.minImageCount = selectedImageCount;
    createInfo.imageFormat = selectedFormat.format;
    createInfo.imageColorSpace = selectedFormat.colorSpace;
    createInfo.imageExtent = selectedExtent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createInfo.preTransform = caps.currentTransform;
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    createInfo.presentMode = selectedPresentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = VK_NULL_HANDLE;

    VkResult result = vkCreateSwapchainKHR(context->device, &createInfo, context->HostAllocCallbacks(), &handle);
    if (result != VK_SUCCESS) {
        LOG_ERROR(Renderer, "Failed to create swapchain: {}", string_VkResult(result));
        handle = VK_NULL_HANDLE;
        return false;
    }

    uint32_t actualImageCount = 0;
    vkGetSwapchainImagesKHR(context->device, handle, &actualImageCount, nullptr);
    assert(actualImageCount >= Render::FRAME_BUFFER_COUNT && actualImageCount <= SWAPCHAIN_MAX_IMAGES);
    Core::Array<VkImage, SWAPCHAIN_MAX_IMAGES> images;
    vkGetSwapchainImagesKHR(context->device, handle, &actualImageCount, images.Data());

    format = selectedFormat.format;
    colorSpace = selectedFormat.colorSpace;
    extent = selectedExtent;
    usages = createInfo.imageUsage;
    imageCount = actualImageCount;

    for (uint32_t i = 0; i < actualImageCount; i++) {
        swapchainImages.PushBack(images[i]);

        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = images[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = selectedFormat.format;
        viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;

        VkImageView view = VK_NULL_HANDLE;
        vkCreateImageView(context->device, &viewInfo, context->HostAllocCallbacks(), &view);
        swapchainImageViews.PushBack(view);

        const VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        vkCreateSemaphore(context->device, &semaphoreInfo, context->HostAllocCallbacks(), &semaphore);
        presentSemaphores.PushBack(semaphore);
    }
    return true;
}

bool Swapchain::Recreate(uint32_t width, uint32_t height)
{
    vkQueueWaitIdle(context->graphicsQueue);
    Destroy();
    if (!Create(width, height)) { return false; }
    Dump();
    return true;
}

void Swapchain::Dump()
{
    LOG_INFO(Renderer, "=== Swapchain Info ===");
    LOG_INFO(Renderer, "Image Count: {}", imageCount);
    LOG_INFO(Renderer, "Format: {}", string_VkFormat(format));
    LOG_INFO(Renderer, "Color Space: {}", string_VkColorSpaceKHR(colorSpace));
    LOG_INFO(Renderer, "Extent: {}x{}", extent.width, extent.height);
    LOG_INFO(Renderer, "Images: {}", swapchainImages.Size());
    LOG_INFO(Renderer, "Image Views: {}", swapchainImageViews.Size());
}
} // Renderer
