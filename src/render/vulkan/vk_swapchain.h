//
// Created by William on 2025-12-11.
//

#ifndef WILLENGINETESTBED_SWAPCHAIN_H
#define WILLENGINETESTBED_SWAPCHAIN_H

#include <volk.h>

#include "vk_config.h"
#include "core/containers/inline_vector.h"
#include "render/interface/render_interface.h"

namespace Render
{
struct VulkanContext;

struct Swapchain
{
    Swapchain() = delete;

    explicit Swapchain(const VulkanContext* context, uint32_t width, uint32_t height);

    ~Swapchain();


    /**
     *
     * @param width
     * @param height
     * @return False when the surface or swapchain could not be created; handle is then null.
     */
    bool Create(uint32_t width, uint32_t height);

    bool Recreate(uint32_t width, uint32_t height);

    void Destroy();

    void Dump();

    [[nodiscard]] bool IsHDR() const { return format == SWAPCHAIN_HDR_FORMAT && colorSpace == SWAPCHAIN_HDR_COLORSPACE; }

    VkSwapchainKHR handle{};
    VkFormat format{};
    VkColorSpaceKHR colorSpace{};
    VkPresentModeKHR presentMode{VK_PRESENT_MODE_FIFO_KHR};
    bool bVsync{true};
    VkExtent2D extent{};
    VkImageUsageFlags usages{};
    uint32_t imageCount{};
    Core::InlineVector<VkImage, SWAPCHAIN_MAX_IMAGES> swapchainImages{};
    Core::InlineVector<VkImageView, SWAPCHAIN_MAX_IMAGES> swapchainImageViews{};
    Core::InlineVector<VkSemaphore, SWAPCHAIN_MAX_IMAGES> presentSemaphores{};
    /** Id of the last present this swapchain accepted, 0 before the first; ids are the render frame number + 1. */
    uint64_t lastPresentId{0};

private:
    const VulkanContext* context;
};
} // Renderer

#endif //WILLENGINETESTBED_SWAPCHAIN_H
