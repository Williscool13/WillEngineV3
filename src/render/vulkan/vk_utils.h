//
// Created by William on 2025-12-11.
//

#ifndef WILL_ENGINE_VK_UTILS_H
#define WILL_ENGINE_VK_UTILS_H

#include <spdlog/spdlog.h>
#include <vulkan/vk_enum_string_helper.h>

#include "render/gpu_failure.h"

namespace Render
{
void ReportDeviceFault();

#ifdef WDEBUG
void BeginGpuMarkerFrame();

uint32_t CurrentGpuMarkerFrame();

/** Called on the device-fault report after the GPU markers, from the thread that hit device lost. */
void SetDeviceFaultDump(void (*dumpFn)(void*), void* user);

void WriteGpuPassMarker(VkCommandBuffer cmd, bool bAsync, bool bEnd, uint32_t passIndex, const char* passName);

void WriteGpuDispatchMarker(VkCommandBuffer cmd, bool bEnd, uint32_t dispatchIndex, const char* dispatchName);

/** Records which mega buffer bytes a load touches until it finishes; loads overlapping in flight break, and syncval's copy/BLAS hazards are checked against these ranges. */
void TrackGeometryLoadBegin(VkCommandBuffer transferCmd, VkCommandBuffer graphicsCmd, VkDeviceSize positionBegin, VkDeviceSize positionSize, VkDeviceSize indexBegin, VkDeviceSize indexSize, const char* model);

void TrackGeometryLoadEnd(VkCommandBuffer transferCmd);
#endif

#define VK_CHECK(x)                                                          \
    do {                                                                     \
        VkResult err = x;                                                    \
        if (err) {                                                           \
            SPDLOG_CRITICAL("Vulkan error: {}", string_VkResult(err));       \
            SPDLOG_CRITICAL("  at {}:{}", __FILE__, __LINE__);               \
            SPDLOG_CRITICAL("  call: {}", #x);                               \
            if (err == VK_ERROR_DEVICE_LOST) { Render::FailOnDeviceLost(); } \
            std::abort();                                                    \
        }                                                                    \
    } while (0)
}

#endif //WILL_ENGINE_VK_UTILS_H
