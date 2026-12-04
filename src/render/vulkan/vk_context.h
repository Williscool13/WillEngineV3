//
// Created by William on 2025-12-11.
//

#ifndef WILLENGINETESTBED_VULKAN_CONTEXT_H
#define WILLENGINETESTBED_VULKAN_CONTEXT_H

#include <volk.h>
#include <vk_mem_alloc.h>
#include <tracy/TracyVulkan.hpp>

struct SDL_Window;

namespace Core
{
class MemoryManager;
}

namespace Render
{
struct DeviceInfo
{
    VkPhysicalDeviceProperties2 properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    VkPhysicalDeviceDescriptorBufferPropertiesEXT descriptorBufferProps{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
    VkPhysicalDeviceMeshShaderPropertiesEXT meshShaderProps{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT};
    VkPhysicalDeviceSubgroupProperties subgroupProps{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR accelerationStructureProps{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    bool bREBAR{false};
};

/** Which present id/wait extension pair is enabled (one is required); V2 also needs a surface that reports both capabilities. */
enum class PresentWaitMode : uint8_t { None, V1, V2 };

struct VulkanContextDesc
{
    bool bForceNoREBAR{false};
    bool bForceNoPresentWait{false};
    bool bEnableSyncValidation{false};
    bool bEnableGpuMarkers{false};
};

struct VulkanContext
{
    static DeviceInfo deviceInfo;

    VkInstance instance{};
    VkSurfaceKHR surface{};
    VkPhysicalDevice physicalDevice{};
    VkDevice device{};
    VkQueue graphicsQueue{};
    uint32_t graphicsQueueFamily{};
    VkQueue transferQueue{};
    uint32_t transferQueueFamily{};
    VmaAllocator allocator{};
    VkDebugUtilsMessengerEXT debugMessenger{};
    VkDebugUtilsMessengerEXT addressBindingMessenger{};

    // May be null
    VkQueue computeQueue{};
    uint32_t computeQueueFamily{UINT32_MAX};

    uint32_t bufferSharingFamilies[3]{};
    uint32_t bufferSharingFamilyCount{0};
    uint32_t imageSharingFamilies[2]{};
    uint32_t imageSharingFamilyCount{0};

    /**
     * Images opt in per image: graphics+compute for RDG images the async cut touches, plus transfer for asset images uploaded on the transfer queue.
     * @param info image create info to patch
     * @param bTransfer include the transfer family
     * @returns the info with sharingMode and the family list applied (EXCLUSIVE if fewer than 2 distinct families)
     */
    [[nodiscard]] VkImageCreateInfo ApplyImageSharing(VkImageCreateInfo info, bool bTransfer) const
    {
        const uint32_t* families = bTransfer ? bufferSharingFamilies : imageSharingFamilies;
        const uint32_t count = bTransfer ? bufferSharingFamilyCount : imageSharingFamilyCount;
        if (count >= 2) {
            info.sharingMode = VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount = count;
            info.pQueueFamilyIndices = families;
        }
        return info;
    }

    /**
     * Buffers are always VK_SHARING_MODE_CONCURRENT engine-wide across all distinct queue families.
     * @param info buffer create info to patch
     * @returns the info with sharingMode and the family list applied (EXCLUSIVE fallback if fewer than 2 distinct families)
     */
    [[nodiscard]] VkBufferCreateInfo ApplyBufferSharing(VkBufferCreateInfo info) const
    {
        if (bufferSharingFamilyCount >= 2) {
            info.sharingMode = VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount = bufferSharingFamilyCount;
            info.pQueueFamilyIndices = bufferSharingFamilies;
        }
        return info;
    }

    // Optional Extensions
    bool bMaintenance9Enabled{false};
    bool bMeshShaderQueriesEnabled{false};
    bool bPipelineExecutablePropertiesEnabled{false};
    bool bDeviceFaultEnabled{false};
    bool bFifoLatestReadyEnabled{false};
    PresentWaitMode presentWaitMode{PresentWaitMode::V2};

    VmaVulkanFunctions vulkanFunctions{};

    VkAllocationCallbacks hostAllocationCallbacks{};

    [[nodiscard]] const VkAllocationCallbacks* HostAllocCallbacks() const { return &hostAllocationCallbacks; }

    VulkanContext() = default;

    VulkanContext(SDL_Window* window, Core::MemoryManager& memoryManager, const VulkanContextDesc& desc);

    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;

    VulkanContext(VulkanContext&&) = delete;

#if PROFILER_ENABLED
    TracyVkCtx tracyContext;
#endif
};
} // Renderer

#endif //WILLENGINETESTBED_VULKAN_CONTEXT_H
