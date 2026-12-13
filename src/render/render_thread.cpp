//
// Created by William on 2025-12-09.
//

#include "render/render_thread.h"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <thread>
#include <enkiTS/src/TaskScheduler.h>
#include <SDL3/SDL.h>
#include <glm/gtc/packing.hpp>
#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>
#include <tracy/TracyVulkan.hpp>

#include "render/renderer.h"
#include "render/render_utils.h"
#include "render/gpu_dispatcher.h"
#include "render/vulkan/vk_context.h"
#include "render/vulkan/vk_helpers.h"
#include "render/vulkan/vk_render_extents.h"
#include "render/resource_manager.h"
#include "render/vulkan/vk_swapchain.h"
#include "render/vulkan/vk_utils.h"
#include "platform/file_utils.h"
#include "platform/paths.h"
#include "render/render-graph/render_graph.h"
#include "render/render-graph/render_pass.h"
#include "render/shaders/constants_interop.h"
#include "render/shaders/push_constant_interop.h"
#include "render/shaders/flags_interop.h"

#include "render/types/render_types.h"
#include "render/vulkan/vk_imgui_wrapper.h"
#include "backends/imgui_impl_vulkan.h"
#include "core/containers/inline_string.h"
#include "core/containers/span.h"
#include "core/memory/memory_manager.h"
#include "core/string_id.h"
#include "core/time/frame_stamp.h"
#include "core/math/constants.h"
#include "core/math/math_helpers.h"
#include "render/interface/frame_sync.h"
#include "utils/logging/log.h"
#include "render/pipelines/pipeline_manager.h"
#include "render/render-view/render_view_helpers.h"
#include "render/post-processing/post_processing.h"

#if WILL_EDITOR
#include "render/debug_readback_buffer.h"
#include "render/shaders/instancing_interop.h"
#endif


namespace Render
{
static int64_t SteadyUs(std::chrono::steady_clock::time_point time)
{
    return std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
}

RenderThread::RenderThread() = default;

RenderThread::RenderThread(Core::MemoryManager& memoryManager, Render::FrameSync* engineRenderSynchronization, enki::TaskScheduler* scheduler,
                           SDL_Window* window, uint32_t width, uint32_t height, const VulkanContextDesc& contextDesc)
    : memoryManager(&memoryManager), window(window), engineRenderSynchronization(engineRenderSynchronization), scheduler(scheduler)
{
    Core::TlsfAllocator& renderAlloc = memoryManager.Render();
    Core::TlsfAllocator& assetScratchAlloc = memoryManager.AssetsScratch();

    context = new(memoryManager.RenderAllocRaw(sizeof(VulkanContext))) VulkanContext(window, memoryManager, contextDesc);
    swapchain = new(memoryManager.RenderAllocRaw(sizeof(Swapchain))) Swapchain(context, width, height);
    renderExtents = new(memoryManager.RenderAllocRaw(sizeof(RenderExtents))) RenderExtents(width, height, 1.0f);
    resourceManager = new(memoryManager.RenderAllocRaw(sizeof(ResourceManager))) ResourceManager(context);
    Core::Array<VkDescriptorSetLayout, 3> layouts{
        resourceManager->bindlessSamplerTextureDescriptorBuffer.descriptorSetLayout.handle,
        resourceManager->bindlessRDGTransientDescriptorBuffer.descriptorSetLayout.handle,
        resourceManager->bindlessRDGRTDescriptorBuffer.descriptorSetLayout.handle
    };
    pipelineManager = new(memoryManager.RenderAllocRaw(sizeof(PipelineManager))) PipelineManager(context, resourceManager, renderAlloc, assetScratchAlloc, layouts);
    imgui = new(memoryManager.RenderAllocRaw(sizeof(ImguiWrapper))) ImguiWrapper(context, window, Render::FRAME_BUFFER_COUNT, swapchain->format, pipelineManager->GetPipelineCache());
    engineRenderSynchronization->imguiTextureQueue.UpdateTexFunc = ImGui_ImplVulkan_UpdateTexture;
    engineRenderSynchronization->imguiTextureQueue.InFlightFrames = Render::FRAME_BUFFER_COUNT;

    tempImageBarriers = Core::Vector<VkImageMemoryBarrier2>(&renderAlloc, Core::AllocTag::Render);

    for (RenderSynchronization& frameSync : frameSynchronization) {
        frameSync = RenderSynchronization(context);
        frameSync.Initialize();
    }

    //
    {
        VkSemaphoreTypeCreateInfo timelineTypeInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        timelineTypeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        timelineTypeInfo.initialValue = 0;
        VkSemaphoreCreateInfo semaphoreCreateInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &timelineTypeInfo};
        VK_CHECK(vkCreateSemaphore(context->device, &semaphoreCreateInfo, context->HostAllocCallbacks(), &asyncComputeTimelineSemaphore));
        VK_CHECK(vkCreateSemaphore(context->device, &semaphoreCreateInfo, context->HostAllocCallbacks(), &uniformUploadTimelineSemaphore));
    }

    renderArena = Core::VirtualArena(memoryManager.Virtual(), 16ull * 1024 * 1024, Core::AllocTag::Render, "render");
    renderGraph = new(memoryManager.RenderAllocRaw(sizeof(RenderGraph))) RenderGraph(context, resourceManager, renderAlloc, renderArena.Get());
#ifdef WDEBUG
    SetDeviceFaultDump([](void* graph) { static_cast<RenderGraph*>(graph)->DumpTraceHistory(); }, renderGraph);
#endif
    screenCapture = new(memoryManager.RenderAllocRaw(sizeof(RenderScreenCapture))) RenderScreenCapture(context, scheduler);
    shadowBakeReadback.context = context;
    deformBlas.Init(context, resourceManager, &renderAlloc);
    // Vulkan-side NRD init is deferred to the first Record when DenoiserMode::NRD is selected
    nrdDenoiser = new(memoryManager.RenderAllocRaw(sizeof(NrdDenoiser))) NrdDenoiser(context, renderAlloc);
    pipelineStatsQuery.Init(context);
    frameDoneWaiter.Init(context);
#if WILL_EDITOR
    RegisterDebugReadbacks();
#endif
}

RenderThread::~RenderThread()
{
    pipelineStatsQuery.Destroy(context->device, context->HostAllocCallbacks());
    frameDoneWaiter.Destroy();
    screenCapture->~RenderScreenCapture();

    for (auto& sync : frameSynchronization) {
        sync = RenderSynchronization{};
    }

    vkDestroySemaphore(context->device, asyncComputeTimelineSemaphore, context->HostAllocCallbacks());
    vkDestroySemaphore(context->device, uniformUploadTimelineSemaphore, context->HostAllocCallbacks());

    shadowBakeReadback.buffer = {};
    deformBlas.Destroy();
    nrdDenoiser->~NrdDenoiser();
    pipelineManager->~PipelineManager();
#ifdef WDEBUG
    SetDeviceFaultDump(nullptr, nullptr);
#endif
    renderGraph->~RenderGraph();
    resourceManager->~ResourceManager();
    renderExtents->~RenderExtents();
    {
        std::lock_guard lock(engineRenderSynchronization->imguiTextureQueueMutex);
        engineRenderSynchronization->imguiTextureQueue.Shutdown();
    }
    imgui->~ImguiWrapper();
    swapchain->~Swapchain();
    context->~VulkanContext();
}

void RenderThread::InitializePipelineManager(GPUDispatcher* _gpuDispatcher)
{
    gpuDispatcher = _gpuDispatcher;
    pipelineManager->RegisterPipelines();
}

void RenderThread::Start()
{
    bShouldExit.store(false, std::memory_order_release);

    thisThread = std::jthread([this] { ThreadMain(); });
}

void RenderThread::RequestShutdown()
{
    bShouldExit.store(true, std::memory_order_release);
    engineRenderSynchronization->renderFrames.Release();
}

void RenderThread::Join()
{
    thisThread.join();
}

void RenderThread::ThreadMain()
{
    ZoneScoped;
    tracy::SetThreadName("RenderThread");
    scheduler->RegisterExternalTaskThread();
    if (!bRenderingDisabled) {
        StartVsyncSources();
        frameDoneWaiter.Start();
    }


    while (!bShouldExit.load()) {
        heartbeat.fetch_add(1, std::memory_order_relaxed);
#ifdef WDEBUG
        if (TakeDebugGpuFault(DebugGpuFault::Stall)) {
            LOG_WARN(Renderer, "Debug GPU fault: render thread stalling");
            while (true) { std::this_thread::sleep_for(std::chrono::seconds(1)); }
        }
        if (TakeDebugGpuFault(DebugGpuFault::DeviceLost)) { FailOnDeviceLost(); }
#endif
        pipelineManager->Update(frameNumber);
        // Wait for frame
        bool bHasFrame; {
            ZoneScopedN("Idle - WaitForFrame");
            const auto waitStart = std::chrono::steady_clock::now();
            bHasFrame = engineRenderSynchronization->renderFrames.AcquireFor(std::chrono::milliseconds(1));
            const auto waitEnd = std::chrono::steady_clock::now();
            frameIdleMs += std::chrono::duration<float, std::milli>(waitEnd - waitStart).count();
            if (bHasFrame) { framePickupUs = SteadyUs(waitEnd); }
        }

        if (bShouldExit.load()) {
            break;
        }

        if (bHasFrame) {
            // Render Frame
            {
                currentFrameInFlight = frameNumber % Render::FRAME_BUFFER_COUNT;
                uint32_t frameBufferIndex = engineRenderSynchronization->renderFrameBuffer[currentFrameInFlight];
                Render::FrameBuffer& frameBuffer = engineRenderSynchronization->frameBuffers[frameBufferIndex];
                ImDrawDataSnapshot& imguiSnapshot = engineRenderSynchronization->imguiDataSnapshots[frameBufferIndex];
                assert(frameBuffer.currentFrameBuffer == currentFrameInFlight);


                bEngineRequestsRecreate |= frameBuffer.swapchainRecreateCommand.bEngineCommandsRecreate;
                bSwapchainFault |= framePresentWaiter.TakeFault();
                const bool bHasWindowExtent = frameBuffer.swapchainRecreateCommand.windowWidth > 0 && frameBuffer.swapchainRecreateCommand.windowHeight > 0;
                const bool bEngineRecreate = bHasWindowExtent && bEngineRequestsRecreate;
                if (!frameBuffer.swapchainRecreateCommand.bIsMinimized && (bEngineRecreate || bRenderRequestsRecreate || bSwapchainFault)) {
                    ZoneScopedN("SwapchainRecreate");
                    if (bSwapchainFault) {
                        constexpr int64_t FAULT_STREAK_WINDOW_US = 10'000'000;
                        constexpr uint32_t MAX_FAULT_STREAK = 3;
                        const int64_t nowUs = SteadyUs(std::chrono::steady_clock::now());
                        if (nowUs - swapchainFaultStreakStartUs > FAULT_STREAK_WINDOW_US) {
                            swapchainFaultStreakStartUs = nowUs;
                            swapchainFaultStreak = 0;
                        }
                        if (++swapchainFaultStreak > MAX_FAULT_STREAK) { FailGpu("swapchain keeps failing after rebuilds"); }
                    }
                    vkQueueWaitIdle(context->graphicsQueue);
                    gpuDispatcher->WaitAsyncComputeIdle();

                    StopVsyncSources();
                    swapchain->bVsync = frameBuffer.swapchainRecreateCommand.bVsync;
                    const uint32_t width = bEngineRecreate ? frameBuffer.swapchainRecreateCommand.windowWidth : swapchain->extent.width;
                    const uint32_t height = bEngineRecreate ? frameBuffer.swapchainRecreateCommand.windowHeight : swapchain->extent.height;
                    if (!swapchain->Recreate(width, height)) { FailGpu("swapchain could not be recreated"); }
                    LOG_INFO(Renderer, "Swapchain Recreated ({})", bEngineRecreate ? "engine" : bSwapchainFault ? "fault" : "out of date");
                    if (!bRenderingDisabled) {
                        StartVsyncSources();
                    }
                    if (bEngineRecreate) { renderExtents->ApplySwapchainResize(width, height); }
                    renderGraph->InvalidateAllSwapchainAssociated();

                    bRenderRequestsRecreate = false;
                    bEngineRequestsRecreate = false;
                    bSwapchainFault = false;
                    frameBuffer.swapchainRecreateCommand.bEngineCommandsRecreate = false;
                }

                if (!bRenderingDisabled && windowMonitor.load(std::memory_order_relaxed) != vblankMonitor) {
                    StopVsyncSources();
                    StartVsyncSources();
                }

                if (frameBuffer.viewportResizeCommand.bEngineCommandsResize) {
                    vkQueueWaitIdle(context->graphicsQueue);
                    gpuDispatcher->WaitAsyncComputeIdle();
                    LOG_INFO(Renderer, "Viewport remade");

                    renderExtents->ApplyOutputResize(frameBuffer.viewportResizeCommand.sizeX, frameBuffer.viewportResizeCommand.sizeY);
                    frameBuffer.viewportResizeCommand.bEngineCommandsResize = false;
                    renderGraph->InvalidateAllViewportAssociated();
                }
                const Render::ViewportRect& presentRect = frameBuffer.presentRect;
                if (presentRect.sizeX > 0 && presentRect.sizeY > 0) {
                    renderExtents->SetPresentRect(presentRect.offsetX, presentRect.offsetY, presentRect.sizeX, presentRect.sizeY);
                }

                if (frameBuffer.mainViewFamily.settings.resolutionScale != lastResolutionScale) {
                    vkQueueWaitIdle(context->graphicsQueue);
                    gpuDispatcher->WaitAsyncComputeIdle();
                    renderExtents->UpdateScale(frameBuffer.mainViewFamily.settings.resolutionScale);
                    lastResolutionScale = frameBuffer.mainViewFamily.settings.resolutionScale;
                    renderGraph->InvalidateAllViewportAssociated();
                }

                // Wait for the frame N - 3 to finish using resources
                RenderSynchronization& currentRenderSynchronization = frameSynchronization[currentFrameInFlight];
                if (bRenderingDisabled) {
                    SubmitAcquisitions(currentRenderSynchronization, frameBuffer);
                }
                else {
                    RenderFrame(currentFrameInFlight, currentRenderSynchronization, frameBuffer, imguiSnapshot);
                }

                frameNumber++;
                Core::gRenderFrame.store(frameNumber, std::memory_order_relaxed);
            }

            FrameMark;
            engineRenderSynchronization->gameFrames.Release();
        }

        gpuDispatcher->DrainGraphics();
    }

    while (!gpuDispatcher->IsGraphicsIdle()) {
        gpuDispatcher->DrainGraphics();
    }

    vkDeviceWaitIdle(context->device);
    StopVsyncSources();
    frameDoneWaiter.Stop();
}

void RenderThread::StartVsyncSources()
{
    vsyncGridFeed.SetDropsStaleFrames(swapchain->presentMode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR);
    vblankMonitor = windowMonitor.load(std::memory_order_relaxed);
    if (vblankThread.Start(vblankMonitor, &vsyncGridFeed)) {
        framePresentWaiter.Start(context, swapchain->handle, nullptr);
        return;
    }
    vsyncGridFeed.Reset("new swapchain");
    vsyncGridFeed.SetSource(VsyncGridSource::PresentComplete);
    framePresentWaiter.Start(context, swapchain->handle, &vsyncGridFeed);
}

void RenderThread::StopVsyncSources()
{
    vblankThread.Stop();
    framePresentWaiter.Stop();
}

void RenderThread::SubmitAcquisitions(RenderSynchronization& renderSync, Render::FrameBuffer& frameBuffer)
{
    ZoneScoped;
    VK_CHECK(vkWaitForFences(context->device, 1, &renderSync.renderFence, true, UINT64_MAX));
    VK_CHECK(vkResetFences(context->device, 1, &renderSync.renderFence));

    VK_CHECK(vkResetCommandBuffer(renderSync.commandBuffer, 0));
    VkCommandBufferBeginInfo beginInfo = VkHelpers::CommandBufferBeginInfo();
    VK_CHECK(vkBeginCommandBuffer(renderSync.commandBuffer, &beginInfo));
    ProcessAcquisitions(renderSync.commandBuffer, frameBuffer.imageAcquireOperations);
    VK_CHECK(vkEndCommandBuffer(renderSync.commandBuffer));

    VkCommandBufferSubmitInfo commandBufferSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.commandBuffer);
    VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&commandBufferSubmitInfo, nullptr, nullptr);
    VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, renderSync.renderFence));
    statisticsManager.Publish();
}

void RenderThread::RenderFrame(uint32_t currentFrameIndex, RenderSynchronization& renderSync, Render::FrameBuffer& frameBuffer, ImDrawDataSnapshot& imguiSnapshot)
{
    ZoneScoped;

    const auto wallNow = std::chrono::steady_clock::now();
    if (lastWallFrameTime.time_since_epoch().count() != 0) {
        const float wallMs = std::chrono::duration<float, std::milli>(wallNow - lastWallFrameTime).count();
        if (wallMs < 1000.0f) {
            smoothedWallFrameMs = smoothedWallFrameMs <= 0.0f ? wallMs : smoothedWallFrameMs + (wallMs - smoothedWallFrameMs) * 0.02f;
            const float workMs = std::max(wallMs - frameIdleMs - frameGpuWaitMs - framePresentWaitMs, 0.0f);
            smoothedWorkFrameMs += (workMs - smoothedWorkFrameMs) * 0.02f;
            smoothedGpuWaitMs += (frameGpuWaitMs - smoothedGpuWaitMs) * 0.02f;
            smoothedPresentWaitMs += (framePresentWaitMs - smoothedPresentWaitMs) * 0.02f;
        }
    }
    lastWallFrameTime = wallNow;
    frameIdleMs = 0.0f;
    frameGpuWaitMs = 0.0f;
    framePresentWaitMs = 0.0f;
    statisticsManager.scratch.wallFrameMs = smoothedWallFrameMs;
    statisticsManager.scratch.workFrameMs = smoothedWorkFrameMs;
    statisticsManager.scratch.gpuWaitMs = smoothedGpuWaitMs;
    statisticsManager.scratch.presentWaitMs = smoothedPresentWaitMs;

    //
    {
        ZoneScopedN("WaitForFence");
        const auto waitStart = std::chrono::steady_clock::now();
        VK_CHECK(vkWaitForFences(context->device, 1, &renderSync.renderFence, true, UINT64_MAX));
        const auto waitEnd = std::chrono::steady_clock::now();
        frameGpuWaitMs += std::chrono::duration<float, std::milli>(waitEnd - waitStart).count();
        frameFenceDoneUs = SteadyUs(waitEnd);
        VK_CHECK(vkResetFences(context->device, 1, &renderSync.renderFence));
    }

    const PipelineStatsResults pipelineStats = pipelineStatsQuery.Collect(context->device, currentFrameIndex);
    statisticsManager.scratch.fragmentInvocations = pipelineStats.fragmentInvocations;
    statisticsManager.scratch.computeInvocations = pipelineStats.computeInvocations;
    statisticsManager.scratch.meshInvocations = pipelineStats.meshInvocations;
    statisticsManager.scratch.gpuProfile = renderGraph->CollectGPUProfile(currentFrameIndex);
    const float gpuSpanMs = statisticsManager.scratch.gpuProfile.spanMs;
    if (gpuSpanMs > 0.0f) {
        smoothedGpuSpanMs = smoothedGpuSpanMs <= 0.0f ? gpuSpanMs : smoothedGpuSpanMs + (gpuSpanMs - smoothedGpuSpanMs) * 0.02f;
    }
    statisticsManager.scratch.gpuSpanMs = smoothedGpuSpanMs;
    screenCapture->ResolveScreenshot(currentFrameIndex);
    screenCapture->ResolveProbeCapture(currentFrameIndex);
    shadowBakeReadback.Resolve(currentFrameIndex);

    VK_CHECK(vkResetCommandBuffer(renderSync.preCutCommandBuffer, 0));
    VK_CHECK(vkResetCommandBuffer(renderSync.commandBuffer, 0));
    VK_CHECK(vkResetCommandBuffer(renderSync.asyncComputeCommandBuffer, 0));
    VK_CHECK(vkResetCommandBuffer(renderSync.uniformUploadCommandBuffer, 0));
    VkCommandBufferBeginInfo beginInfo = VkHelpers::CommandBufferBeginInfo();
    VK_CHECK(vkBeginCommandBuffer(renderSync.preCutCommandBuffer, &beginInfo));
    VK_CHECK(vkBeginCommandBuffer(renderSync.commandBuffer, &beginInfo));
    VK_CHECK(vkBeginCommandBuffer(renderSync.asyncComputeCommandBuffer, &beginInfo));
    VK_CHECK(vkBeginCommandBuffer(renderSync.uniformUploadCommandBuffer, &beginInfo));
    frameDoneWaiter.RecordBeginTimestamp(renderSync.preCutCommandBuffer, frameBuffer.renderFrame);

    //
    {
        VkMemoryBarrier2 cutHeadBarrier{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT,
        };
        VkDependencyInfo cutHeadDepInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        cutHeadDepInfo.memoryBarrierCount = 1;
        cutHeadDepInfo.pMemoryBarriers = &cutHeadBarrier;
        vkCmdPipelineBarrier2(renderSync.asyncComputeCommandBuffer, &cutHeadDepInfo);
    }
    pipelineStatsQuery.Begin(renderSync.preCutCommandBuffer, currentFrameIndex, 0);
    pipelineStatsQuery.Begin(renderSync.commandBuffer, currentFrameIndex, 1);

#ifdef ENABLE_VULKAN_VALIDATION
    VkDebugUtilsObjectNameInfoEXT nameInfo{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    nameInfo.objectType = VK_OBJECT_TYPE_COMMAND_BUFFER;
    nameInfo.objectHandle = reinterpret_cast<uint64_t>(renderSync.commandBuffer);
    Core::InlineString<64> cmdBufferName;
    cmdBufferName.len = snprintf(cmdBufferName.buf, 64, "CommandBuffer %llu", static_cast<unsigned long long>(frameNumber));
    nameInfo.pObjectName = cmdBufferName.c_str();
    vkSetDebugUtilsObjectNameEXT(context->device, &nameInfo);
#endif

#ifdef WDEBUG
    Core::InlineString<32> asyncCutLabelName = Core::InlineString<32>::Format("Async Cut F%llu", static_cast<unsigned long long>(frameNumber));
    Core::InlineString<32> preCutLabelName = Core::InlineString<32>::Format("Pre Cut F%llu", static_cast<unsigned long long>(frameNumber));
    Core::InlineString<32> frameLabelName = Core::InlineString<32>::Format("Frame F%llu", static_cast<unsigned long long>(frameNumber));
    VkDebugUtilsLabelEXT asyncCutLabel = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = asyncCutLabelName.c_str()};
    VkDebugUtilsLabelEXT preCutLabel = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = preCutLabelName.c_str()};
    VkDebugUtilsLabelEXT frameLabel = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = frameLabelName.c_str()};
    vkCmdBeginDebugUtilsLabelEXT(renderSync.asyncComputeCommandBuffer, &asyncCutLabel);
    vkCmdBeginDebugUtilsLabelEXT(renderSync.preCutCommandBuffer, &preCutLabel);
    vkCmdBeginDebugUtilsLabelEXT(renderSync.commandBuffer, &frameLabel);
#endif

    RenderResponseCode res;
    //
    {
        TracyVkZone(context->tracyContext, renderSync.commandBuffer, "Frame");
        ProcessAcquisitions(renderSync.preCutCommandBuffer, frameBuffer.imageAcquireOperations);
        res = RecordFrame(currentFrameIndex, renderSync.preCutCommandBuffer, renderSync.commandBuffer, renderSync.uniformUploadCommandBuffer, renderSync.asyncComputeCommandBuffer, frameBuffer, imguiSnapshot);
    }
    // ends if not already ended
    pipelineStatsQuery.End(renderSync.preCutCommandBuffer, currentFrameIndex, 0);
    pipelineStatsQuery.End(renderSync.commandBuffer, currentFrameIndex, 1);
    statisticsManager.Publish();
    TracyVkCollect(context->tracyContext, renderSync.commandBuffer);
#ifdef WDEBUG
    vkCmdEndDebugUtilsLabelEXT(renderSync.commandBuffer);
    vkCmdEndDebugUtilsLabelEXT(renderSync.preCutCommandBuffer);
    vkCmdEndDebugUtilsLabelEXT(renderSync.asyncComputeCommandBuffer);
#endif
    frameDoneWaiter.RecordRenderedTimestamp(renderSync.commandBuffer, frameBuffer.renderFrame);
    VK_CHECK(vkEndCommandBuffer(renderSync.preCutCommandBuffer));
    VK_CHECK(vkEndCommandBuffer(renderSync.commandBuffer));
    VK_CHECK(vkEndCommandBuffer(renderSync.asyncComputeCommandBuffer));
    VK_CHECK(vkEndCommandBuffer(renderSync.uniformUploadCommandBuffer));

    const bool bUniformUploads = renderGraph->HasUniformUploads();
    if (bUniformUploads) {
        ZoneScopedN("UniformUploadSubmit");
        ++uniformUploadTimelineValue;
        VkCommandBufferSubmitInfo uniformUploadCmdSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.uniformUploadCommandBuffer);
        VkSemaphoreSubmitInfo uniformUploadSignalInfo = VkHelpers::TimelineSemaphoreSubmitInfo(uniformUploadTimelineSemaphore, uniformUploadTimelineValue, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&uniformUploadCmdSubmitInfo, nullptr, &uniformUploadSignalInfo);
        gpuDispatcher->SubmitAsyncCompute(submitInfo);
    }

    //
    {
        ZoneScopedN("AsyncComputeSubmit");
        ++asyncComputeTimelineValue;
        VkCommandBufferSubmitInfo asyncCmdSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.asyncComputeCommandBuffer);
        VkSemaphoreSubmitInfo timelineSignalInfo = VkHelpers::TimelineSemaphoreSubmitInfo(asyncComputeTimelineSemaphore, asyncComputeTimelineValue, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&asyncCmdSubmitInfo, nullptr, &timelineSignalInfo);
        gpuDispatcher->SubmitAsyncCompute(submitInfo);
    }

    const VkPipelineStageFlags2 crossCutMask = renderGraph->GetCrossCutWaitStageMask();
    const VkPipelineStageFlags2 timelineWaitStageMask = crossCutMask != 0 ? crossCutMask : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    int64_t submitUs = 0;
    auto submitPreCut = [this, &renderSync, &submitUs, bUniformUploads] {
        ZoneScopedN("PreCutSubmit");
        VkCommandBufferSubmitInfo commandBufferSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.preCutCommandBuffer);
        VkSemaphoreSubmitInfo uniformUploadWaitInfo = VkHelpers::TimelineSemaphoreSubmitInfo(uniformUploadTimelineSemaphore, uniformUploadTimelineValue, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&commandBufferSubmitInfo, bUniformUploads ? &uniformUploadWaitInfo : nullptr, nullptr);
        submitUs = SteadyUs(std::chrono::steady_clock::now());
        VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE));
    };

    switch (res) {
        case RENDER_REQUESTED_RECREATE:
        {
            submitPreCut();
            VkCommandBufferSubmitInfo commandBufferSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.commandBuffer);
            VkSemaphoreSubmitInfo timelineWaitInfo = VkHelpers::TimelineSemaphoreSubmitInfo(asyncComputeTimelineSemaphore, asyncComputeTimelineValue, timelineWaitStageMask);
            VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&commandBufferSubmitInfo, &timelineWaitInfo, nullptr);
            VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, renderSync.renderFence));
        }
        break;
        case SUCCESS:
        {
#ifdef WDEBUG
            if (renderGraph->IsFrameCorrupted()) {
                LOG_CRITICAL(Renderer, "[RDG] Frame recorded with undeclared resource accesses (see errors above); dropping submission and requesting engine shutdown");
                VkSubmitInfo2 submitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
                VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, renderSync.renderFence));
                bRenderRequestsShutdown.store(true, std::memory_order_relaxed);
                break;
            }
#endif
            submitPreCut();
            //
            {
                ZoneScopedN("MainSubmit");
                VkCommandBufferSubmitInfo commandBufferSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.commandBuffer);
                VkSemaphoreSubmitInfo timelineWaitInfo = VkHelpers::TimelineSemaphoreSubmitInfo(asyncComputeTimelineSemaphore, asyncComputeTimelineValue, timelineWaitStageMask);
                VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&commandBufferSubmitInfo, &timelineWaitInfo, nullptr);
                VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE));
                renderPickupStamps.Push(frameBuffer.renderFrame, framePickupUs);
                renderFenceDoneStamps.Push(frameBuffer.renderFrame, frameFenceDoneUs);
                renderSubmitStamps.Push(frameBuffer.renderFrame, submitUs);
            }

            uint32_t swapchainImageIndex;
            //
            {
                ZoneScopedN("AcquireSwapchainImage");
                constexpr uint64_t ACQUIRE_TIMEOUT_NS = 2'000'000'000;
                const auto waitStart = std::chrono::steady_clock::now();
                VkResult e = vkAcquireNextImageKHR(context->device, swapchain->handle, ACQUIRE_TIMEOUT_NS, renderSync.swapchainSemaphore, nullptr, &swapchainImageIndex);
                framePresentWaitMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count();
#ifdef WDEBUG
                if (e == VK_SUCCESS && TakeDebugGpuFault(DebugGpuFault::Acquire)) {
                    VkSemaphoreSubmitInfo acquiredWait = VkHelpers::SemaphoreSubmitInfo(renderSync.swapchainSemaphore, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
                    VkSubmitInfo2 drainInfo = VkHelpers::SubmitInfo(nullptr, &acquiredWait, nullptr);
                    drainInfo.commandBufferInfoCount = 0;
                    VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &drainInfo, VK_NULL_HANDLE));
                    e = VK_TIMEOUT;
                }
#endif
                if (e == VK_ERROR_DEVICE_LOST) { FailOnDeviceLost(); }
                if (e != VK_SUCCESS && e != VK_SUBOPTIMAL_KHR) {
                    if (e == VK_ERROR_OUT_OF_DATE_KHR) {
                        LOG_INFO(Renderer, "Swapchain acquire failed ({})", string_VkResult(e));
                        bRenderRequestsRecreate = true;
                    }
                    else {
                        LOG_WARN(Renderer, "Swapchain acquire failed ({}); rebuilding the swapchain", string_VkResult(e));
                        bSwapchainFault = true;
                    }
                    const VkSubmitInfo2 submitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
                    VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, renderSync.renderFence));
                    break;
                }
            }

            //
            {
                ZoneScopedN("ImGuiTextures");
                std::lock_guard lock(engineRenderSynchronization->imguiTextureQueueMutex);
                engineRenderSynchronization->imguiTextureQueue.ProcessRequests(&imguiSnapshot.DrawData);
            }
            //
            {
                ZoneScopedN("PresentRecord");
                VK_CHECK(vkResetCommandBuffer(renderSync.presentCommandBuffer, 0));
                VK_CHECK(vkBeginCommandBuffer(renderSync.presentCommandBuffer, &beginInfo));
                RecordPresent(renderSync.presentCommandBuffer, swapchainImageIndex, frameBuffer, imguiSnapshot);
                frameDoneWaiter.RecordDoneTimestamp(renderSync.presentCommandBuffer, frameBuffer.renderFrame);
                VK_CHECK(vkEndCommandBuffer(renderSync.presentCommandBuffer));
            }
            //
            {
                ZoneScopedN("QueueSubmit");
                VkCommandBufferSubmitInfo commandBufferSubmitInfo = VkHelpers::CommandBufferSubmitInfo(renderSync.presentCommandBuffer);
                VkSemaphoreSubmitInfo swapchainWaitInfo = VkHelpers::SemaphoreSubmitInfo(renderSync.swapchainSemaphore, VK_PIPELINE_STAGE_2_BLIT_BIT);
                const VkSemaphoreSubmitInfo signalInfos[2] = {
                    VkHelpers::SemaphoreSubmitInfo(swapchain->presentSemaphores[swapchainImageIndex], VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT),
                    frameDoneWaiter.SignalInfo(frameBuffer.renderFrame),
                };
                VkSubmitInfo2 submitInfo = VkHelpers::SubmitInfo(&commandBufferSubmitInfo, &swapchainWaitInfo, nullptr);
                submitInfo.signalSemaphoreInfoCount = 2;
                submitInfo.pSignalSemaphoreInfos = signalInfos;
                VK_CHECK(vkQueueSubmit2(context->graphicsQueue, 1, &submitInfo, renderSync.renderFence));
                frameDoneWaiter.OnSubmitted(frameBuffer.renderFrame);
            }
            //
            {
                ZoneScopedN("QueuePresent");
                VkPresentInfoKHR presentInfo = VkHelpers::PresentInfo(&swapchain->handle, nullptr, &swapchainImageIndex);
                presentInfo.pWaitSemaphores = &swapchain->presentSemaphores[swapchainImageIndex];
                const uint64_t presentId = frameBuffer.renderFrame + 1;
                const VkPresentId2KHR presentId2{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, .swapchainCount = 1, .pPresentIds = &presentId};
                const VkPresentIdKHR presentId1{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &presentId};
                if (context->presentWaitMode == PresentWaitMode::V2) { presentInfo.pNext = &presentId2; }
                else if (context->presentWaitMode == PresentWaitMode::V1) { presentInfo.pNext = &presentId1; }
                const auto waitStart = std::chrono::steady_clock::now();
                VkResult presentResult = vkQueuePresentKHR(context->graphicsQueue, &presentInfo);
                framePresentWaitMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count();
#ifdef WDEBUG
                if (TakeDebugGpuFault(DebugGpuFault::Present)) { presentResult = VK_ERROR_UNKNOWN; }
#endif
                if (presentResult == VK_SUCCESS || presentResult == VK_SUBOPTIMAL_KHR) {
                    swapchain->lastPresentId = presentId;
                    framePresentWaiter.OnPresented(presentId);
                }
                else if (presentResult == VK_ERROR_OUT_OF_DATE_KHR) {
                    LOG_INFO(Renderer, "Swapchain present failed ({})", string_VkResult(presentResult));
                    bRenderRequestsRecreate = true;
                }
                else if (presentResult == VK_ERROR_DEVICE_LOST) { FailOnDeviceLost(); }
                else {
                    LOG_WARN(Renderer, "Swapchain present failed ({}); rebuilding the swapchain", string_VkResult(presentResult));
                    bSwapchainFault = true;
                }
            }
        }
        break;
    }
}

void RenderThread::RecordPresent(VkCommandBuffer cmd, uint32_t swapchainImageIndex, const Render::FrameBuffer& frameBuffer, ImDrawDataSnapshot& imguiSnapshot)
{
    ZoneScoped;
#ifdef WDEBUG
    Core::InlineString<32> presentLabelName = Core::InlineString<32>::Format("Present F%llu", static_cast<unsigned long long>(frameNumber));
    VkDebugUtilsLabelEXT presentLabel = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, .pLabelName = presentLabelName.c_str()};
    vkCmdBeginDebugUtilsLabelEXT(cmd, &presentLabel);
#endif

    const VkImage swapchainImage = swapchain->swapchainImages[swapchainImageIndex];
    const VkImageSubresourceRange colorRange = VkHelpers::SubresourceRange(VK_IMAGE_ASPECT_COLOR_BIT);
    VkDependencyInfo depInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    depInfo.imageMemoryBarrierCount = 1;

    VkImageMemoryBarrier2 toTransferDst = VkHelpers::ImageMemoryBarrier(swapchainImage, colorRange,
                                                                        VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_UNDEFINED,
                                                                        VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    depInfo.pImageMemoryBarriers = &toTransferDst;
    vkCmdPipelineBarrier2(cmd, &depInfo);

    const ResourceDimensions& srcDims = renderGraph->GetImageDimensions(presentSourceTexture);
    const Core::Array<uint32_t, 2> vpOffset = renderExtents->GetPresentOffset();
    const Core::Extent2D vpExtent = renderExtents->GetPresentExtent();
    const uint32_t dstLeft = std::min(vpOffset[0], swapchain->extent.width);
    const uint32_t dstRight = std::min(vpOffset[0] + vpExtent.width, swapchain->extent.width);
    const uint32_t dstTop = std::min(vpOffset[1], swapchain->extent.height);
    const uint32_t dstBottom = std::min(vpOffset[1] + vpExtent.height, swapchain->extent.height);

    if (dstLeft < dstRight && dstTop < dstBottom) {
        VkImageBlit2 blitRegion{};
        blitRegion.sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2;
        blitRegion.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blitRegion.srcSubresource.layerCount = 1;
        blitRegion.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blitRegion.dstSubresource.layerCount = 1;
        blitRegion.srcOffsets[0] = {0, 0, 0};
        blitRegion.srcOffsets[1] = {static_cast<int32_t>(srcDims.width), static_cast<int32_t>(srcDims.height), 1};
        blitRegion.dstOffsets[0] = {static_cast<int32_t>(dstLeft), static_cast<int32_t>(dstBottom), 0};
        blitRegion.dstOffsets[1] = {static_cast<int32_t>(dstRight), static_cast<int32_t>(dstTop), 1};

        VkBlitImageInfo2 blitInfo{};
        blitInfo.sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2;
        blitInfo.srcImage = renderGraph->GetImageHandle(presentSourceTexture);
        blitInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blitInfo.dstImage = swapchainImage;
        blitInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blitInfo.regionCount = 1;
        blitInfo.pRegions = &blitRegion;
        blitInfo.filter = VK_FILTER_LINEAR;
        vkCmdBlitImage2(cmd, &blitInfo);
    }

    VkPipelineStageFlags2 lastStage = VK_PIPELINE_STAGE_2_BLIT_BIT;
    VkAccessFlags2 lastAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkImageLayout lastLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    if (frameBuffer.bDrawImgui) {
        VkImageMemoryBarrier2 toColorAttachment = VkHelpers::ImageMemoryBarrier(swapchainImage, colorRange,
                                                                                lastStage, lastAccess, lastLayout,
                                                                                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                                                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        depInfo.pImageMemoryBarriers = &toColorAttachment;
        vkCmdPipelineBarrier2(cmd, &depInfo);

        const VkRenderingAttachmentInfo imguiAttachment = VkHelpers::RenderingAttachmentInfo(swapchain->swapchainImageViews[swapchainImageIndex], nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const VkRenderingInfo renderInfo = VkHelpers::RenderingInfo(swapchain->extent, &imguiAttachment, nullptr);
        vkCmdBeginRendering(cmd, &renderInfo);
        ImGui_ImplVulkan_RenderDrawData(&imguiSnapshot.DrawData, cmd);
        vkCmdEndRendering(cmd);

        lastStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        lastAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        lastLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    VkImageMemoryBarrier2 toPresent = VkHelpers::ImageMemoryBarrier(swapchainImage, colorRange,
                                                                    lastStage, lastAccess, lastLayout,
                                                                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    depInfo.pImageMemoryBarriers = &toPresent;
    vkCmdPipelineBarrier2(cmd, &depInfo);

#ifdef WDEBUG
    vkCmdEndDebugUtilsLabelEXT(cmd);
#endif
}

void RenderThread::ProcessAcquisitions(VkCommandBuffer cmd, Core::Span<Render::ImageAcquireOperation> imageAcquireOperations)
{
    ZoneScoped;
    if (imageAcquireOperations.IsEmpty()) {
        return;
    }

    tempImageBarriers.Clear();
    tempImageBarriers.Reserve(imageAcquireOperations.Size());
    for (const auto& op : imageAcquireOperations) {
        VkImageMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        barrier.pNext = nullptr;
        barrier.srcStageMask = op.srcStageMask;
        barrier.srcAccessMask = op.srcAccessMask;
        barrier.dstStageMask = op.dstStageMask;
        barrier.dstAccessMask = op.dstAccessMask;
        barrier.oldLayout = static_cast<VkImageLayout>(op.oldLayout);
        barrier.newLayout = static_cast<VkImageLayout>(op.newLayout);
        barrier.srcQueueFamilyIndex = op.srcQueueFamilyIndex;
        barrier.dstQueueFamilyIndex = op.dstQueueFamilyIndex;
        barrier.image = reinterpret_cast<VkImage>(op.image);
        barrier.subresourceRange.aspectMask = op.aspectMask;
        barrier.subresourceRange.baseMipLevel = op.baseMipLevel;
        barrier.subresourceRange.levelCount = op.levelCount;
        barrier.subresourceRange.baseArrayLayer = op.baseArrayLayer;
        barrier.subresourceRange.layerCount = op.layerCount;
        tempImageBarriers.PushBack(barrier);
    }

    VkDependencyInfo depInfo{};
    depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    depInfo.pNext = nullptr;
    depInfo.dependencyFlags = 0;
    depInfo.imageMemoryBarrierCount = tempImageBarriers.Size();
    depInfo.pImageMemoryBarriers = tempImageBarriers.Data();
    vkCmdPipelineBarrier2(cmd, &depInfo);
}

#if WILL_EDITOR
void RenderThread::RegisterDebugReadbacks()
{
    struct InstanceMeshletOffsets
    {
        InstanceMeshletOffsetPrefixSum data[1024];
    };
    struct IntermediateMeshlets
    {
        IntermediateMeshlet data[128];
    };
    struct VisibleMeshlets
    {
        CompactedMeshlet data[128];
    };
    struct ShadeDispatchReadback
    {
        BucketDispatchParameters data[16];
    };
    struct LightDispatchReadback
    {
        BucketDispatchParameters data[16];
    };
    struct CursorLitPixel
    {
        uint16_t rgba[4];
    };

    resourceManager->debugReadback.Register<CursorLitPixel>(
        "Cursor Lit HDR",
        [this](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGTexture lit = debugCursorReadback.litTexture;
            if (!lit.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Cursor Lit"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadCopyImage(lit);
            pass.WriteTransferBuffer(dst);
            pass.Execute([this, lit, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferImageCopy region{};
                region.bufferOffset = dstOffset;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageOffset = {static_cast<int32_t>(debugCursorReadback.pixel[0]), static_cast<int32_t>(debugCursorReadback.pixel[1]), 0};
                region.imageExtent = {1, 1, 1};
                vkCmdCopyImageToBuffer(cmd, graph.GetImageHandle(lit), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, graph.GetBufferHandle(dst), 1, &region);
            });
        },
        [this](const CursorLitPixel& d) {
            const glm::vec2 rg = glm::unpackHalf2x16(static_cast<uint32_t>(d.rgba[0]) | (static_cast<uint32_t>(d.rgba[1]) << 16u));
            const glm::vec2 ba = glm::unpackHalf2x16(static_cast<uint32_t>(d.rgba[2]) | (static_cast<uint32_t>(d.rgba[3]) << 16u));
            const float luminance = 0.2126f * rg.x + 0.7152f * rg.y + 0.0722f * ba.x;
            ImGui::Text("Pixel (%u, %u)", debugCursorReadback.pixel[0], debugCursorReadback.pixel[1]);
            ImGui::Text("HDR: %.5f  %.5f  %.5f  (A %.3f)", rg.x, rg.y, ba.x, ba.y);
            ImGui::Text("Luminance: %.5f", luminance);
            ImGui::Text("Scene luminance: %.5f", luminance / preExposure);
        }
    );

    resourceManager->debugReadback.Register<ShadeDispatchReadback>(
        "Shade Dispatch Parameters",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer(SHADING_DISPATCH_BUCKETING_BUFFER);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Shade Dispatch"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(ShadeDispatchReadback)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const ShadeDispatchReadback& d) {
            if (ImGui::BeginTable("ShadeDispatchTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("Index");
                ImGui::TableSetupColumn("Material");
                ImGui::TableSetupColumn("Tiles");
                ImGui::TableHeadersRow();
                for (int i = 0; i < 16; ++i) {
                    const BucketDispatchParameters& p = d.data[i];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", i);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", p.bucketIndex);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", p.xDispatch);
                }
                ImGui::EndTable();
            }
        }
    );

    resourceManager->debugReadback.Register<LightDispatchReadback>(
        "Light Dispatch Parameters",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer(LIGHTING_DISPATCH_BUCKETING_BUFFER);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Light Dispatch"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(LightDispatchReadback)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const LightDispatchReadback& d) {
            if (ImGui::BeginTable("LightDispatchTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("Index");
                ImGui::TableSetupColumn("Lighting");
                ImGui::TableSetupColumn("Tiles");
                ImGui::TableHeadersRow();
                for (int i = 0; i < 16; ++i) {
                    const BucketDispatchParameters& p = d.data[i];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", i);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", p.bucketIndex);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", p.xDispatch);
                }
                ImGui::EndTable();
            }
        }
    );

    resourceManager->debugReadback.Register<InstanceMeshletOffsets>(
        "Instance Meshlet Offsets",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer("instance_meshlet_offsets"_sid);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Instance Meshlet Offsets"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(InstanceMeshletOffsets)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const InstanceMeshletOffsets& d) {
            if (ImGui::BeginTable("InstanceMeshletOffsetsTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("Instance");
                ImGui::TableSetupColumn("Offset");
                ImGui::TableSetupColumn("Count");
                ImGui::TableSetupColumn("LOD");
                ImGui::TableSetupColumn("Primitive Index");
                ImGui::TableHeadersRow();
                for (int i = 0; i < 1024; ++i) {
                    if (d.data[i].count == 0) { continue; }
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", i);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", d.data[i].offset);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", d.data[i].count);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", d.data[i].lod);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", d.data[i].primitiveIndex);
                }
                ImGui::EndTable();
            }
        }
    );

    resourceManager->debugReadback.Register<InstancingMeshletDispatchIndirect>(
        "Meshlet Dispatch Args",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer("meshlet_count_dispatch_args"_sid);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Meshlet Dispatch Args"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(InstancingMeshletDispatchIndirect)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const InstancingMeshletDispatchIndirect& d) {
            ImGui::Text("Total Meshlets: %u", d.totalMeshlets);
            ImGui::Text("Dispatch Groups: (%u, %u, %u)", d.x, d.y, d.z);
        }
    );

    resourceManager->debugReadback.Register<IntermediateMeshlets>(
        "Intermediate Meshlets",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer("intermediate_meshlets"_sid);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Intermediate Meshlets"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(IntermediateMeshlets)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const IntermediateMeshlets& d) {
            if (ImGui::BeginTable("IntermediateMeshletsTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("Index");
                ImGui::TableSetupColumn("Instance Index");
                ImGui::TableSetupColumn("Visible");
                ImGui::TableSetupColumn("Local Meshlet Index");
                ImGui::TableSetupColumn("LOD");
                ImGui::TableHeadersRow();
                for (int i = 0; i < 128; ++i) {
                    uint32_t instanceIndex = d.data[i].instanceIndex & 0x7FFFFFFF;
                    bool visible = (d.data[i].instanceIndex >> 31) & 1;
                    uint32_t meshletIndex = d.data[i].meshletIndexWithinLOD & 0x3FFFFFFF;
                    uint32_t lod = d.data[i].meshletIndexWithinLOD >> 30;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", i);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", instanceIndex);
                    ImGui::TableNextColumn();
                    ImGui::Text("%s", visible ? "Yes" : "No");
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", meshletIndex);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", lod);
                }
                ImGui::EndTable();
            }
        }
    );

    resourceManager->debugReadback.Register<VisibleMeshlets>(
        "Visible Meshlets",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer("visible_meshlets"_sid);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Visible Meshlets"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(VisibleMeshlets)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const VisibleMeshlets& d) {
            if (ImGui::BeginTable("VisibleMeshletsTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("Index");
                ImGui::TableSetupColumn("Instance Index");
                ImGui::TableSetupColumn("Local Meshlet Index");
                ImGui::TableSetupColumn("LOD");
                ImGui::TableHeadersRow();
                for (int i = 0; i < 128; ++i) {
                    uint32_t meshletIndex = d.data[i].meshletIndexWithinLOD & 0x3FFFFFFF;
                    uint32_t lod = d.data[i].meshletIndexWithinLOD >> 30;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", i);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", d.data[i].instanceIndex);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", meshletIndex);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", lod);
                }
                ImGui::EndTable();
            }
        }
    );

    resourceManager->debugReadback.Register<InstancingCompactedMeshletDispatchIndirect>(
        "Compacted Dispatch Args",
        [](RenderGraph& graph, RDGBuffer dst, size_t dstOffset) {
            const RDGBuffer src = graph.FindBuffer("compacted_meshlet_dispatch_args"_sid);
            if (!src.IsValid()) { return; }
            RenderPass& pass = graph.AddPass("[Debug] Readback Compacted Dispatch Args"_sid, VK_PIPELINE_STAGE_2_COPY_BIT, Render::RenderCategory::Debug);
            pass.ReadTransferBuffer(src);
            pass.WriteTransferBuffer(dst);
            pass.Execute([src, dst, dstOffset](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
                VkBufferCopy copy{0, dstOffset, sizeof(InstancingCompactedMeshletDispatchIndirect)};
                vkCmdCopyBuffer(cmd, graph.GetBufferHandle(src), graph.GetBufferHandle(dst), 1, &copy);
            });
        },
        [](const InstancingCompactedMeshletDispatchIndirect& d) {
            ImGui::Text("Total Visible Meshlets: %u", d.totalVisibleMeshlets);
            static constexpr const char* REGION_NAMES[MESHLET_REGION_COUNT] = {"Opaque", "Opaque 2S", "Cutout", "Cutout 2S", "Deformed", "Deformed 2S", "Deformed Cut", "Deformed Cut 2S"};
            for (uint32_t r = 0; r < MESHLET_REGION_COUNT; r++) {
                ImGui::Text("%-10s base %u count %u groups (%u, %u, %u)", REGION_NAMES[r], d.regionBase[r], d.regionArgs[r].w, d.regionArgs[r].x, d.regionArgs[r].y, d.regionArgs[r].z);
            }
        }
    );
}
#endif

void RenderThread::UploadFrameUniforms(const Render::ViewFamily& viewFamily, const Core::Extent2D renderExtent, float renderDeltaTime, SceneResources& scene) const
{
    ZoneScoped;
    // Scene Data
    const HostBufferMapping sceneMapping = renderGraph->OpenHostBuffer(SCENE_DATA_BUFFER, SCENE_DATA_BUFFER_SIZE);
    scene.sceneData = sceneMapping.buffer;
    auto* sceneData = static_cast<SceneData*>(sceneMapping.data);
    sceneData[0] = GenerateSceneData(viewFamily.mainView, viewFamily.settings.aaConfig, renderExtent, frameNumber, renderDeltaTime, viewFamily.settings.resolutionScale);
    sceneData[0].preExposure = preExposure;
    sceneData[0].prevPreExposure = prevPreExposure;
    sceneData[0].framerateScale = framerateScale;
    const Render::RenderView cullFreezeView{viewFamily.settings.cullFreezeView, viewFamily.settings.cullFreezeView};
    sceneData[CULL_FREEZE_SCENE_DATA_INDEX] = GenerateSceneData(cullFreezeView, viewFamily.settings.aaConfig, renderExtent, frameNumber, renderDeltaTime, viewFamily.settings.resolutionScale);
    for (uint32_t view = 0; view <= CULL_FREEZE_SCENE_DATA_INDEX; ++view) { sceneData[view].modelCopy = renderGraph->GetCurrentFrameIndex(); }

    const uint32_t analyticLightCount = viewFamily.lights.analyticLightCount;
    const uint32_t triLightCount = viewFamily.lights.triLightCount;
    const uint32_t totalLightLimit = triLightCount > 0 ? static_cast<uint32_t>(MAX_ANALYTIC_LIGHTS) + triLightCount : analyticLightCount;
    const size_t emissiveWorkCount = viewFamily.lights.emissiveTriWork.Size();

    const HostBufferWrite lightDst = renderGraph->OpenHostBufferMirrored(LIGHT_DATA_BUFFER, LIGHT_DATA_BUFFER_SIZE);
    scene.lightData = lightDst.buffer;
    {
        ZoneScopedN("Lights");
        const glm::vec3& dir = viewFamily.lights.directionalLight.direction;
        DirectionalLightData directional{};
        directional.directionIntensity = {dir, viewFamily.lights.directionalLight.bEnabled ? viewFamily.lights.directionalLight.intensity : 0.0f};
        directional.angularRadius = glm::radians(viewFamily.lights.directionalLight.angularRadiusDegrees);
        directional.volumetricScale = viewFamily.lights.directionalLight.volumetricScale;
        directional.packedColor = PackColorRGB8(viewFamily.lights.directionalLight.color);
        lightDst.Write(offsetof(LightData, directionalLight), &directional, sizeof(directional));

        const int32_t counts[4] = {static_cast<int32_t>(totalLightLimit), static_cast<int32_t>(viewFamily.lights.analyticLightCount), static_cast<int32_t>(viewFamily.lights.emissiveMeshletCount), static_cast<int32_t>(viewFamily.lights.emissiveMeshCount)};
        lightDst.Write(offsetof(LightData, lightCount), counts, sizeof(counts));

        const LightInfo* payload = viewFamily.lights.lightPayload.Data();
        size_t cursor = 0;
        for (const Core::DirtyRun& run : viewFamily.lights.lightRuns) {
            lightDst.Write(offsetof(LightData, lights) + run.offset * sizeof(LightInfo), payload + cursor, run.count * sizeof(LightInfo));
            cursor += run.count;
        }
    }

    if (emissiveWorkCount > 0) {
        const HostBufferMapping work = renderGraph->OpenHostBuffer(EMISSIVE_TRI_WORK_BUFFER, emissiveWorkCount * sizeof(EmissiveTriLightWork));
        scene.emissiveTriWork = work.buffer;
        memcpy(work.data, viewFamily.lights.emissiveTriWork.Data(), emissiveWorkCount * sizeof(EmissiveTriLightWork));
    }

    // Reflection probes
    const auto probeCount = static_cast<uint32_t>(viewFamily.probes.reflectionProbes.Size());
    const HostBufferMapping probes = renderGraph->OpenHostBuffer(REFLECTION_PROBE_BUFFER, REFLECTION_PROBE_BUFFER_SIZE);
    scene.reflectionProbes = probes.buffer;
    if (probeCount > 0) {
        memcpy(probes.data, viewFamily.probes.reflectionProbes.Data(), probeCount * sizeof(ReflectionProbeGPU));
    }

}

void RenderThread::UploadModelUniforms(Render::ViewFamily& viewFamily, const SceneBufferSizes& bufferSizes, SceneResources& scene) const
{
    ZoneScoped;

    if (viewFamily.renderables.instanceCount > 0) {
        ZoneScopedN("Instances");
        const HostBufferWrite dst = renderGraph->OpenHostBufferMirrored(GEOMETRY_INSTANCE_BUFFER, bufferSizes.instanceBufferSize);
        scene.instances = dst.buffer;
        const Instance* payload = viewFamily.renderables.instancePayload.Data();
        size_t cursor = 0;
        for (const Core::DirtyRun& run : viewFamily.renderables.instanceRuns) {
            dst.Write(run.offset * sizeof(Instance), payload + cursor, run.count * sizeof(Instance));
            cursor += run.count;
        }
    }

    if (viewFamily.renderables.modelCount > 0) {
        ZoneScopedN("Models");
        const HostBufferWrite dst = renderGraph->OpenHostBufferShared(GEOMETRY_MODEL_BUFFER, bufferSizes.modelBufferSize);
        scene.models = dst.buffer;
        const Model* payload = viewFamily.renderables.modelPayload.Data();
        size_t cursor = 0;
        for (const Core::DirtyRun& run : viewFamily.renderables.modelRuns) {
            dst.Write(run.offset * sizeof(Model), payload + cursor, run.count * sizeof(Model));
            cursor += run.count;
        }
        const uint32_t copy = renderGraph->GetCurrentFrameIndex();
        const Model* dynamicPayload = viewFamily.renderables.modelDynamicPayload.Data();
        const uint32_t* dynamicRows = viewFamily.renderables.modelDynamicRows.Data();
        for (size_t i = 0; i < viewFamily.renderables.modelDynamicRows.Size(); ++i) {
            dst.Write((dynamicRows[i] + copy) * sizeof(Model), dynamicPayload + i, sizeof(Model));
        }
    }

    //
    {
        ZoneScopedN("DeformedGeometry");
        const HostBufferWrite dst = renderGraph->OpenHostBufferMirrored(GEOMETRY_DEFORM_TABLE_BUFFER, DEFORM_TABLE_BUFFER_SIZE);
        scene.deformTable = dst.buffer;
        DeformedGeometry* payload = viewFamily.renderables.deformPayload.Data();
        for (DeformedGeometry& row : viewFamily.renderables.deformPayload) { row.vertices = resourceManager->deformVertexPool.address; }
        size_t cursor = 0;
        for (const Core::DirtyRun& run : viewFamily.renderables.deformRuns) {
            dst.Write(run.offset * sizeof(DeformedGeometry), payload + cursor, run.count * sizeof(DeformedGeometry));
            cursor += run.count;
        }
    }

    if (!viewFamily.renderables.deformPoses.IsEmpty()) {
        ZoneScopedN("DeformPoses");
        const size_t bytes = viewFamily.renderables.deformPoses.Size() * sizeof(DeformJoint);
        const HostBufferMapping dst = renderGraph->OpenHostBuffer(GEOMETRY_DEFORM_POSE_BUFFER, bytes);
        scene.deformPoses = dst.buffer;
        memcpy(dst.data, viewFamily.renderables.deformPoses.Data(), bytes);
    }

    if (!viewFamily.renderables.deformJobs.IsEmpty()) {
        ZoneScopedN("DeformJobs");
        const size_t bytes = viewFamily.renderables.deformJobs.Size() * sizeof(DeformJob);
        const HostBufferMapping dst = renderGraph->OpenHostBuffer(GEOMETRY_DEFORM_JOB_BUFFER, bytes);
        scene.deformJobs = dst.buffer;
        memcpy(dst.data, viewFamily.renderables.deformJobs.Data(), bytes);
    }

    if (viewFamily.renderables.materialCount > 0) {
        {
            ZoneScopedN("Materials");
            const HostBufferWrite dst = renderGraph->OpenHostBufferMirrored(GEOMETRY_MATERIAL_BUFFER, bufferSizes.materialBufferSize);
            scene.materials = dst.buffer;
            const MaterialProperties* payload = viewFamily.renderables.materialPayload.Data();
            size_t cursor = 0;
            for (const Core::DirtyRun& run : viewFamily.renderables.materialRuns) {
                dst.Write(run.offset * sizeof(MaterialProperties), payload + cursor, run.count * sizeof(MaterialProperties));
                cursor += run.count;
            }
        }

        ZoneScopedN("Dispatch Resets");
        const HostBufferMapping shadeDispatch = renderGraph->OpenHostBuffer(SHADING_DISPATCH_BUCKETING_BUFFER, bufferSizes.shadeDispatchBufferSize, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        scene.shadingBucketingDispatches = shadeDispatch.buffer;
        auto* shadeDispatchBuffer = static_cast<BucketDispatchParameters*>(shadeDispatch.data);
        for (uint32_t i = 0; i < viewFamily.renderables.materialCount; ++i) {
            shadeDispatchBuffer[i] = {.xDispatch = 0, .yDispatch = 1, .zDispatch = 1, .bucketIndex = i};
        }

        const HostBufferMapping lightDispatch = renderGraph->OpenHostBuffer(LIGHTING_DISPATCH_BUCKETING_BUFFER, bufferSizes.lightingDispatchBufferSize, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        scene.lightingBucketingDispatches = lightDispatch.buffer;
        auto* lightDispatchBuffer = static_cast<BucketDispatchParameters*>(lightDispatch.data);
        for (size_t i = 0; i < pipelineManager->GetLightingPipelines().Size(); ++i) {
            lightDispatchBuffer[i] = {.xDispatch = 0, .yDispatch = 1, .zDispatch = 1, .bucketIndex = static_cast<uint32_t>(i)};
        }
    }
}

void RenderThread::UploadTextUniforms(Render::ViewFamily& viewFamily, const SceneBufferSizes& bufferSizes, SceneResources& scene) const
{
    ZoneScoped;

    if (viewFamily.text.worldGlyphQuads.IsEmpty()) { return; }

    const HostBufferMapping glyphs = renderGraph->OpenHostBuffer(TEXT_GLYPH_QUAD_BUFFER, bufferSizes.glyphQuadBufferSize);
    scene.textGlyphQuads = glyphs.buffer;
    memcpy(glyphs.data, viewFamily.text.worldGlyphQuads.Data(), viewFamily.text.worldGlyphQuads.Size() * sizeof(WorldGlyphQuad));

    const uint32_t instCount = viewFamily.text.textInstances.Size();
    const HostBufferMapping textInstances = renderGraph->OpenHostBuffer(TEXT_INSTANCE_BUFFER, bufferSizes.textInstanceBufferSize);
    scene.textInstances = textInstances.buffer;
    auto* instDst = static_cast<TextInstanceData*>(textInstances.data);
    for (uint32_t i = 0; i < instCount; ++i) {
        const Render::TextInstanceDataFull& src = viewFamily.text.textInstances[i];
        instDst[i] = {
            .modelIndex = src.modelIndex,
            .stableIdLo = static_cast<uint32_t>(src.stableId & 0xFFFFFFFFu),
            .stableIdHi = static_cast<uint32_t>(src.stableId >> 32u),
            .flags = src.modelFlags,
        };
    }

    const HostBufferMapping textMaterials = renderGraph->OpenHostBuffer(TEXT_MATERIAL_BUFFER, bufferSizes.textMaterialBufferSize);
    scene.textMaterials = textMaterials.buffer;
    memcpy(textMaterials.data, viewFamily.text.textMaterials.Data(), viewFamily.text.textMaterials.Size() * sizeof(TextRenderMaterial));
}

void RenderThread::UploadSpriteUniforms(const Render::ViewFamily& viewFamily, SceneResources& scene) const
{
    ZoneScoped;

    if (viewFamily.spriteDraws.spriteBatches.IsEmpty()) {
        return;
    }

    const uint32_t spriteCount = static_cast<uint32_t>(viewFamily.spriteDraws.sprites.Size());
    const size_t uploadSize = spriteCount * sizeof(SpriteData);

    const HostBufferMapping sprites = renderGraph->OpenHostBuffer(SPRITE_BUFFER, uploadSize);
    scene.sprites = sprites.buffer;
    auto* dst = static_cast<SpriteData*>(sprites.data);

    for (uint32_t i = 0; i < spriteCount; i++) {
        const Render::Sprite& s = viewFamily.spriteDraws.sprites[i];
        dst[i] = {
            .worldPosition = s.worldPosition,
            .pixelSize = s.pixelSize,
            .packedColor = PackColorRGBA8(s.color),
            .stableIdLo = static_cast<uint32_t>(s.stableId & 0xFFFFFFFFu),
            .stableIdHi = static_cast<uint32_t>(s.stableId >> 32u),
            .flags = s.billboard ? SPRITE_FLAG_BILLBOARD : 0u,
        };
    }

}

void RenderThread::UploadUIUniforms(const Render::ViewFamily& viewFamily, const SceneBufferSizes& bufferSizes, SceneResources& scene) const
{
    ZoneScoped;

    if (!viewFamily.ui.uiGlyphQuads.IsEmpty()) {
        const uint32_t quadCount = viewFamily.ui.uiGlyphQuads.Size();
        const HostBufferMapping quads = renderGraph->OpenHostBuffer(UI_GLYPH_QUAD_BUFFER, bufferSizes.uiGlyphQuadBufferSize);
        scene.uiGlyphQuads = quads.buffer;
        memcpy(quads.data, viewFamily.ui.uiGlyphQuads.Data(), quadCount * sizeof(UIGlyphQuad));
    }
}

#ifdef WDEBUG
struct DebugCircleTable
{
    glm::vec2 c8[9];
    glm::vec2 c16[17];
    glm::vec2 c24[25];
    glm::vec2 c32[33];
};

static const DebugCircleTable& GetDebugCircleTable()
{
    static const DebugCircleTable table = [] {
        DebugCircleTable t{};
        auto fill = [](glm::vec2* out, int n) {
            for (int i = 0; i <= n; ++i) {
                const float a = static_cast<float>(i) / static_cast<float>(n) * 2.0f * glm::pi<float>();
                out[i] = {glm::cos(a), glm::sin(a)};
            }
        };
        fill(t.c8, 8);
        fill(t.c16, 16);
        fill(t.c24, 24);
        fill(t.c32, 32);
        return t;
    }();
    return table;
}
#endif

#ifdef WDEBUG
static constexpr uint32_t DEBUG_SOLID_RINGS = 12;
static constexpr uint32_t DEBUG_SOLID_SLICES = 24;

static uint32_t PushSolidSphere(DebugSolidTriangle* out, uint32_t count, const DebugSolidSphere& sphere)
{
    const auto at = [&](uint32_t ring, uint32_t slice) {
        const float theta = glm::pi<float>() * static_cast<float>(ring) / DEBUG_SOLID_RINGS;
        const float phi = glm::two_pi<float>() * static_cast<float>(slice) / DEBUG_SOLID_SLICES;
        return sphere.center + sphere.radius * glm::vec3(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
    };
    for (uint32_t ring = 0; ring < DEBUG_SOLID_RINGS; ++ring) {
        for (uint32_t slice = 0; slice < DEBUG_SOLID_SLICES; ++slice) {
            const glm::vec3 p00 = at(ring, slice);
            const glm::vec3 p01 = at(ring, slice + 1);
            const glm::vec3 p10 = at(ring + 1, slice);
            const glm::vec3 p11 = at(ring + 1, slice + 1);
            if (ring != 0) { out[count++] = {.a = p00, .b = p10, .c = p01, .color = sphere.color}; }
            if (ring != DEBUG_SOLID_RINGS - 1) { out[count++] = {.a = p01, .b = p10, .c = p11, .color = sphere.color}; }
        }
    }
    return count;
}

static uint32_t PushSolidBox(DebugSolidTriangle* out, uint32_t count, const DebugSolidBox& box)
{
    const glm::mat3 rotation = glm::mat3_cast(box.rotation);
    glm::vec3 corners[8];
    for (uint32_t i = 0; i < 8; ++i) {
        const glm::vec3 sign((i & 1) ? 1.0f : -1.0f, (i & 2) ? 1.0f : -1.0f, (i & 4) ? 1.0f : -1.0f);
        corners[i] = box.center + rotation * (sign * box.extents);
    }
    static constexpr uint32_t FACES[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (const auto& face : FACES) {
        out[count++] = {.a = corners[face[0]], .b = corners[face[1]], .c = corners[face[2]], .color = box.color};
        out[count++] = {.a = corners[face[0]], .b = corners[face[2]], .c = corners[face[3]], .color = box.color};
    }
    return count;
}
#endif

void RenderThread::SetupDebugSolidRender(RenderGraph& graph, const Render::ViewFamily& viewFamily, const SceneResources& scene, Core::Extent2D renderExtent, RDGTexture depthTarget,
                                         RDGTexture targetImage, FrameResourceLimits& limits, Core::Arena& arena) const
{
#ifdef WDEBUG
    const ViewFamilyDebugDraws& draws = viewFamily.debugDraws;
    const size_t capacity = draws.debugSolidSpheres.Size() * DEBUG_SOLID_RINGS * DEBUG_SOLID_SLICES * 2 + draws.debugSolidBoxes.Size() * 12;
    if (capacity == 0) { return; }

    const glm::mat4 viewMatrix = viewFamily.mainView.currentViewData.view;
    const Frustum frustum = CreateFrustum(viewFamily.mainView.currentViewData.proj * viewMatrix);
    auto* triangles = arena.AllocArray<DebugSolidTriangle>(capacity);
    uint32_t count = 0;
    for (const DebugSolidSphere& sphere : draws.debugSolidSpheres) {
        if (IntersectsSphere(frustum, sphere.center, sphere.radius)) { count = PushSolidSphere(triangles, count, sphere); }
    }
    for (const DebugSolidBox& box : draws.debugSolidBoxes) {
        if (IntersectsOBB(frustum, box.center, box.extents, glm::mat3_cast(box.rotation))) { count = PushSolidBox(triangles, count, box); }
    }
    if (count == 0) { return; }

    auto* depths = arena.AllocArray<float>(count);
    auto* order = arena.AllocArray<uint32_t>(count);
    for (uint32_t i = 0; i < count; ++i) {
        const DebugSolidTriangle& triangle = triangles[i];
        depths[i] = (viewMatrix * glm::vec4((triangle.a + triangle.b + triangle.c) / 3.0f, 1.0f)).z;
        order[i] = i;
    }
    std::sort(order, order + count, [depths](uint32_t a, uint32_t b) { return depths[a] < depths[b]; });

    limits.highestDebugSolidTriangleCount = std::max(limits.highestDebugSolidTriangleCount, NextPowerOfTwo(count));
    const HostBufferMapping mapping = graph.OpenHostBuffer("debug_solid_triangle_buffer"_sid, limits.highestDebugSolidTriangleCount * sizeof(DebugSolidTriangle));
    auto* mapped = static_cast<DebugSolidTriangle*>(mapping.data);
    for (uint32_t i = 0; i < count; ++i) { mapped[i] = triangles[order[i]]; }
    const RDGBuffer triangleBuffer = mapping.buffer;

    RenderPass& pass = graph.AddPass("Debug Solid"_sid, VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, Render::RenderCategory::Debug);
    pass.WriteColorAttachment(targetImage);
    const bool bHasDepth = depthTarget.IsValid();
    if (bHasDepth) { pass.ReadWriteDepthAttachment(depthTarget); }
    pass.ReadBuffer(scene.sceneData);
    pass.ReadBuffer(triangleBuffer);
    pass.Execute([&, renderExtent, count, bHasDepth, depthTarget, targetImage, triangleBuffer](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        const VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        const VkRect2D scissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
        vkCmdSetScissor(cmd, 0, 1, &scissor);

        const VkRenderingAttachmentInfo colorAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(targetImage), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingInfo renderInfo;
        if (bHasDepth) {
            const VkRenderingAttachmentInfo depthAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(depthTarget), nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, &depthAttachment, nullptr);
        }
        else {
            renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, nullptr, nullptr);
        }
        vkCmdBeginRendering(cmd, &renderInfo);

        const DebugSolidPushConstant pushConstants{
            .sceneData = graph.GetBufferAddress(scene.sceneData),
            .triangleBuffer = graph.GetBufferAddress(triangleBuffer),
            .sceneDataIndex = 0,
            .triangleCount = count,
        };
        const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("debug_solid"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_MESH_BIT_EXT, 0, sizeof(DebugSolidPushConstant), &pushConstants);
        vkCmdDrawMeshTasksEXT(cmd, (count + 31) / 32, 1, 1);
        vkCmdEndRendering(cmd);
    });
#endif
}

void RenderThread::SetupDebugRender(RenderGraph& graph, const Render::ViewFamily& viewFamily, const SceneResources& scene, Core::Extent2D renderExtent, RDGTexture depthTarget, RDGTexture targetImage, RDGTexture stableIdTarget, FrameResourceLimits& limits) const
{
#ifdef WDEBUG
    // Worst-case segment counts for buffer allocation
    size_t totalSegments = 0;
    totalSegments += viewFamily.debugDraws.debugLines.Size(); // 1 segment per line
    totalSegments += viewFamily.debugDraws.debugBoxes.Size() * 12; // 12 edges per box
    totalSegments += viewFamily.debugDraws.debugSpheres.Size() * 96; // 32 segs * 3 circles (max LOD)
    totalSegments += viewFamily.debugDraws.debugRects.Size() * 4; // 4 edges per rect
    totalSegments += viewFamily.debugDraws.debugArrows.Size() * 20; // 4 head lines + 4 head base + 4 shaft edges + 4 start ring + 4 front ring
    totalSegments += viewFamily.debugDraws.debugCylinders.Size() * 52; // 24 top + 24 bottom ring + 4 verticals
    totalSegments += viewFamily.debugDraws.debugCapsules.Size() * 100; // 24 top + 24 bottom ring + 4 verticals + 4 cap arcs * 12

    if (totalSegments == 0) {
        return;
    }

    limits.highestDebugSegmentCount = std::max(limits.highestDebugSegmentCount, NextPowerOfTwo(totalSegments));

    const HostBufferMapping segmentMapping = graph.OpenHostBuffer("debug_segment_buffer"_sid, limits.highestDebugSegmentCount * sizeof(DebugLineSegment));
    const RDGBuffer segmentBuffer = segmentMapping.buffer;
    auto* segments = static_cast<DebugLineSegment*>(segmentMapping.data);

    uint32_t segmentOffset = 0;
    uint32_t ownedSegments = 0;
    const auto stamp = [&](uint32_t first, uint64_t stableId) {
        if (stableId == 0) { return; }
        ownedSegments += segmentOffset - first;
        for (uint32_t i = first; i < segmentOffset; ++i) {
            segments[i].stableIdLo = static_cast<uint32_t>(stableId);
            segments[i].stableIdHi = static_cast<uint32_t>(stableId >> 32u);
        }
    };

    const glm::mat4 viewMatrix = viewFamily.mainView.currentViewData.view;
    const glm::mat4 projMatrix = viewFamily.mainView.currentViewData.proj;
    Frustum mainViewFrustum = CreateFrustum(projMatrix * viewMatrix);

    for (const auto& sphere : viewFamily.debugDraws.debugSpheres) {
        const uint32_t first = segmentOffset;
        if (!IntersectsSphere(mainViewFrustum, sphere.center, sphere.radius)) {
            continue;
        }

        const int segs = GetSphereSegments(sphere.center, viewFamily.mainView.currentViewData.cameraPos, sphere.radius);
        const DebugCircleTable& circles = GetDebugCircleTable();
        const glm::vec2* dirs = segs == 32 ? circles.c32 : (segs == 16 ? circles.c16 : circles.c8);
        for (int i = 0; i < segs; ++i) {
            const glm::vec2 d0 = dirs[i] * sphere.radius;
            const glm::vec2 d1 = dirs[i + 1] * sphere.radius;
            glm::vec3 s = sphere.center;
            // XY
            segments[segmentOffset++] = {
                .a = s + glm::vec3(d0.x, d0.y, 0.0f), .width = sphere.width, .b = s + glm::vec3(d1.x, d1.y, 0.0f), .pad = 0.0f, .color = sphere.color
            };
            // XZ
            segments[segmentOffset++] = {
                .a = s + glm::vec3(d0.x, 0.0f, d0.y), .width = sphere.width, .b = s + glm::vec3(d1.x, 0.0f, d1.y), .pad = 0.0f, .color = sphere.color
            };
            // YZ
            segments[segmentOffset++] = {
                .a = s + glm::vec3(0.0f, d0.x, d0.y), .width = sphere.width, .b = s + glm::vec3(0.0f, d1.x, d1.y), .pad = 0.0f, .color = sphere.color
            };
        }
        stamp(first, sphere.stableId);
    }

    for (const auto& cyl : viewFamily.debugDraws.debugCylinders) {
        const uint32_t first = segmentOffset;
        const float bound = std::sqrt(cyl.radius * cyl.radius + cyl.halfHeight * cyl.halfHeight);
        if (!IntersectsSphere(mainViewFrustum, cyl.center, bound)) {
            continue;
        }
        const glm::mat3 rot = glm::mat3_cast(cyl.rotation);
        const glm::vec3 ax = rot * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 ex = rot * glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 ez = rot * glm::vec3(0.0f, 0.0f, 1.0f);
        const glm::vec3 top = cyl.center + ax * cyl.halfHeight;
        const glm::vec3 bot = cyl.center - ax * cyl.halfHeight;
        constexpr int N = 24;
        const glm::vec2* dirs = GetDebugCircleTable().c24;
        for (int i = 0; i < N; ++i) {
            const glm::vec3 d0 = (dirs[i].x * ex + dirs[i].y * ez) * cyl.radius;
            const glm::vec3 d1 = (dirs[i + 1].x * ex + dirs[i + 1].y * ez) * cyl.radius;
            segments[segmentOffset++] = {.a = top + d0, .width = cyl.width, .b = top + d1, .pad = 0.0f, .color = cyl.color};
            segments[segmentOffset++] = {.a = bot + d0, .width = cyl.width, .b = bot + d1, .pad = 0.0f, .color = cyl.color};
            if (i % (N / 4) == 0) {
                segments[segmentOffset++] = {.a = top + d0, .width = cyl.width, .b = bot + d0, .pad = 0.0f, .color = cyl.color};
            }
        }
        stamp(first, cyl.stableId);
    }

    for (const auto& cap : viewFamily.debugDraws.debugCapsules) {
        const uint32_t first = segmentOffset;
        const float bound = cap.halfHeight + cap.radius;
        if (!IntersectsSphere(mainViewFrustum, cap.center, bound)) {
            continue;
        }
        const glm::mat3 rot = glm::mat3_cast(cap.rotation);
        const glm::vec3 ax = rot * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 ex = rot * glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 ez = rot * glm::vec3(0.0f, 0.0f, 1.0f);
        const glm::vec3 top = cap.center + ax * cap.halfHeight;
        const glm::vec3 bot = cap.center - ax * cap.halfHeight;
        constexpr int N = 24;
        const glm::vec2* dirs = GetDebugCircleTable().c24;
        for (int i = 0; i < N; ++i) {
            const glm::vec3 d0 = (dirs[i].x * ex + dirs[i].y * ez) * cap.radius;
            const glm::vec3 d1 = (dirs[i + 1].x * ex + dirs[i + 1].y * ez) * cap.radius;
            segments[segmentOffset++] = {.a = top + d0, .width = cap.width, .b = top + d1, .pad = 0.0f, .color = cap.color};
            segments[segmentOffset++] = {.a = bot + d0, .width = cap.width, .b = bot + d1, .pad = 0.0f, .color = cap.color};
            if (i % (N / 4) == 0) {
                segments[segmentOffset++] = {.a = top + d0, .width = cap.width, .b = bot + d0, .pad = 0.0f, .color = cap.color};
            }
        }
        // The 12-step half-arc angles land exactly on c24 entries 0..12.
        constexpr int H = 12;
        for (int i = 0; i < H; ++i) {
            const float c0 = dirs[i].x, s0 = dirs[i].y, c1 = dirs[i + 1].x, s1 = dirs[i + 1].y;
            const glm::vec3 exr = ex * cap.radius, ezr = ez * cap.radius, axr = ax * cap.radius;
            segments[segmentOffset++] = {.a = top + c0 * exr + s0 * axr, .width = cap.width, .b = top + c1 * exr + s1 * axr, .pad = 0.0f, .color = cap.color};
            segments[segmentOffset++] = {.a = top + c0 * ezr + s0 * axr, .width = cap.width, .b = top + c1 * ezr + s1 * axr, .pad = 0.0f, .color = cap.color};
            segments[segmentOffset++] = {.a = bot + c0 * exr - s0 * axr, .width = cap.width, .b = bot + c1 * exr - s1 * axr, .pad = 0.0f, .color = cap.color};
            segments[segmentOffset++] = {.a = bot + c0 * ezr - s0 * axr, .width = cap.width, .b = bot + c1 * ezr - s1 * axr, .pad = 0.0f, .color = cap.color};
        }
        stamp(first, cap.stableId);
    }

    for (const auto& line : viewFamily.debugDraws.debugLines) {
        segments[segmentOffset++] = {.a = line.start, .width = line.width, .b = line.end, .pad = 0.0f, .color = line.color};
        stamp(segmentOffset - 1, line.stableId);
    }

    for (const auto& box : viewFamily.debugDraws.debugBoxes) {
        const uint32_t first = segmentOffset;
        glm::mat3 rot = glm::mat3_cast(box.rotation);
        if (!IntersectsOBB(mainViewFrustum, box.center, box.extents, rot)) {
            continue;
        }

        glm::vec3 c[8] = {
            box.center + rot * glm::vec3(-box.extents.x, -box.extents.y, -box.extents.z),
            box.center + rot * glm::vec3(box.extents.x, -box.extents.y, -box.extents.z),
            box.center + rot * glm::vec3(box.extents.x, box.extents.y, -box.extents.z),
            box.center + rot * glm::vec3(-box.extents.x, box.extents.y, -box.extents.z),
            box.center + rot * glm::vec3(-box.extents.x, -box.extents.y, box.extents.z),
            box.center + rot * glm::vec3(box.extents.x, -box.extents.y, box.extents.z),
            box.center + rot * glm::vec3(box.extents.x, box.extents.y, box.extents.z),
            box.center + rot * glm::vec3(-box.extents.x, box.extents.y, box.extents.z),
        };
        static constexpr uint32_t edges[24] = {0, 1, 1, 2, 2, 3, 3, 0, 4, 5, 5, 6, 6, 7, 7, 4, 0, 4, 1, 5, 2, 6, 3, 7};
        for (int i = 0; i < 12; ++i) {
            segments[segmentOffset++] = {.a = c[edges[i * 2]], .width = box.width, .b = c[edges[i * 2 + 1]], .pad = 0.0f, .color = box.color};
        }
        stamp(first, box.stableId);
    }

    for (const auto& rect : viewFamily.debugDraws.debugRects) {
        const uint32_t first = segmentOffset;
        glm::vec3 cx = rect.axisX * rect.halfX;
        glm::vec3 cy = rect.axisY * rect.halfY;
        glm::vec3 corners[4] = {rect.center - cx - cy, rect.center + cx - cy, rect.center + cx + cy, rect.center - cx + cy};
        segments[segmentOffset++] = {.a = corners[0], .width = rect.width, .b = corners[1], .pad = 0.0f, .color = rect.color};
        segments[segmentOffset++] = {.a = corners[1], .width = rect.width, .b = corners[2], .pad = 0.0f, .color = rect.color};
        segments[segmentOffset++] = {.a = corners[2], .width = rect.width, .b = corners[3], .pad = 0.0f, .color = rect.color};
        segments[segmentOffset++] = {.a = corners[3], .width = rect.width, .b = corners[0], .pad = 0.0f, .color = rect.color};
        stamp(first, rect.stableId);
    }

    for (const auto& arrow : viewFamily.debugDraws.debugArrows) {
        const uint32_t first = segmentOffset;
        glm::vec3 dir = arrow.end - arrow.start;
        const float len = glm::length(dir);
        if (len < DIVISION_EPSILON) { continue; }
        dir /= len;

        const glm::vec3 perp1 = glm::normalize(glm::cross(dir, glm::abs(dir.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f)));
        const glm::vec3 perp2 = glm::cross(dir, perp1);

        const float sh = arrow.shaftWidth;
        const float hh = arrow.headSize;
        const glm::vec3 headBase = arrow.end - dir * arrow.headSize;

        // shaft corners at start
        const glm::vec3 sb[4] = {
            arrow.start + perp1 * sh + perp2 * sh,
            arrow.start - perp1 * sh + perp2 * sh,
            arrow.start - perp1 * sh - perp2 * sh,
            arrow.start + perp1 * sh - perp2 * sh,
        };
        // shaft corners at head base (front ring)
        const glm::vec3 se[4] = {
            headBase + perp1 * sh + perp2 * sh,
            headBase - perp1 * sh + perp2 * sh,
            headBase - perp1 * sh - perp2 * sh,
            headBase + perp1 * sh - perp2 * sh,
        };
        // head base corners
        const glm::vec3 hb[4] = {
            headBase + perp1 * hh + perp2 * hh,
            headBase - perp1 * hh + perp2 * hh,
            headBase - perp1 * hh - perp2 * hh,
            headBase + perp1 * hh - perp2 * hh,
        };

        const float w = arrow.width;
        const glm::vec4 col = arrow.color;

        // 4 lines: tip to head base corners
        for (int i = 0; i < 4; ++i) { segments[segmentOffset++] = {.a = arrow.end, .width = w, .b = hb[i], .pad = 0.0f, .color = col}; }
        // 4 edges: head base quad
        for (int i = 0; i < 4; ++i) { segments[segmentOffset++] = {.a = hb[i], .width = w, .b = hb[(i + 1) % 4], .pad = 0.0f, .color = col}; }
        // 4 edges: shaft long edges
        for (int i = 0; i < 4; ++i) { segments[segmentOffset++] = {.a = sb[i], .width = w, .b = se[i], .pad = 0.0f, .color = col}; }
        // 4 edges: start cap ring
        for (int i = 0; i < 4; ++i) { segments[segmentOffset++] = {.a = sb[i], .width = w, .b = sb[(i + 1) % 4], .pad = 0.0f, .color = col}; }
        // 4 edges: front ring (shaft meets head)
        for (int i = 0; i < 4; ++i) { segments[segmentOffset++] = {.a = se[i], .width = w, .b = se[(i + 1) % 4], .pad = 0.0f, .color = col}; }
        stamp(first, arrow.stableId);
    }

    if (segmentOffset == 0) {
        return;
    }

    const uint32_t totalLineSegments = segmentOffset;

    RenderPass& debugDrawPass = graph.AddPass("Debug Draw"_sid, VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, Render::RenderCategory::Debug);
    debugDrawPass.WriteColorAttachment(targetImage);
    bool bHasDepth = depthTarget.IsValid();
    if (bHasDepth) {
        debugDrawPass.ReadWriteDepthAttachment(depthTarget);
    }
    debugDrawPass.ReadBuffer(scene.sceneData);
    debugDrawPass.ReadBuffer(segmentBuffer);
    debugDrawPass.Execute([&, renderExtent, totalLineSegments, bHasDepth, depthTarget, targetImage, segmentBuffer](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        VkRect2D scissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
        vkCmdSetScissor(cmd, 0, 1, &scissor);

        const VkRenderingAttachmentInfo colorAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(targetImage), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingInfo renderInfo;
        if (bHasDepth) {
            const VkRenderingAttachmentInfo depthAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(depthTarget), nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, &depthAttachment, nullptr);
        }
        else {
            renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &colorAttachment, 1, nullptr, nullptr);
        }

        vkCmdBeginRendering(cmd, &renderInfo);

        DebugDrawPushConstant pushConstants{
            .sceneData = graph.GetBufferAddress(scene.sceneData),
            .segmentBuffer = graph.GetBufferAddress(segmentBuffer),
            .sceneDataIndex = 0,
            .totalLineSegments = totalLineSegments,
        };

        const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("debug_render"_sid);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_MESH_BIT_EXT, 0, sizeof(DebugDrawPushConstant), &pushConstants);

        const uint32_t groupCount = (totalLineSegments + 31) / 32;
        vkCmdDrawMeshTasksEXT(cmd, groupCount, 1, 1);

        vkCmdEndRendering(cmd);
    });

    if (ownedSegments == 0 || !bHasDepth || !stableIdTarget.IsValid()) {
        return;
    }

    RenderPass& stableIdPass = graph.AddPass("Debug Draw Stable ID"_sid, VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, Render::RenderCategory::Debug);
    stableIdPass.WriteColorAttachment(stableIdTarget);
    stableIdPass.ReadWriteDepthAttachment(depthTarget);
    stableIdPass.ReadBuffer(scene.sceneData);
    stableIdPass.ReadBuffer(segmentBuffer);
    stableIdPass.Execute([&, renderExtent, totalLineSegments, depthTarget, stableIdTarget, segmentBuffer](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        const PipelineEntry* pipelineEntry = pipelineManager->GetPipelineEntry("debug_render_stable_id"_sid);
        if (!pipelineEntry) { return; }

        const VkViewport viewport = VkHelpers::GenerateViewport(renderExtent.width, renderExtent.height);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        const VkRect2D scissor = VkHelpers::GenerateScissor(renderExtent.width, renderExtent.height);
        vkCmdSetScissor(cmd, 0, 1, &scissor);

        const VkRenderingAttachmentInfo stableIdAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(stableIdTarget), nullptr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const VkRenderingAttachmentInfo depthAttachment = VkHelpers::RenderingAttachmentInfo(graph.GetImageViewHandle(depthTarget), nullptr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        const VkRenderingInfo renderInfo = VkHelpers::RenderingInfo({renderExtent.width, renderExtent.height}, &stableIdAttachment, 1, &depthAttachment, nullptr);
        vkCmdBeginRendering(cmd, &renderInfo);

        const DebugDrawPushConstant pushConstants{
            .sceneData = graph.GetBufferAddress(scene.sceneData),
            .segmentBuffer = graph.GetBufferAddress(segmentBuffer),
            .sceneDataIndex = 0,
            .totalLineSegments = totalLineSegments,
            .bStableIdPass = 1,
        };
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineEntry->pipeline);
        vkCmdPushConstants(cmd, pipelineEntry->layout, VK_SHADER_STAGE_MESH_BIT_EXT, 0, sizeof(DebugDrawPushConstant), &pushConstants);
        vkCmdDrawMeshTasksEXT(cmd, (totalLineSegments + 31) / 32, 1, 1);
        vkCmdEndRendering(cmd);
    });

    return;
#else
    return;
#endif
}
} // Render
