//
// Created by William on 2026-01-19.
//

#ifndef WILL_ENGINE_PIPELINE_MANAGER_H
#define WILL_ENGINE_PIPELINE_MANAGER_H


#include <chrono>
#include <mutex>
#include <string>
#include <volk.h>

#include "pipeline_category.h"
#include "pipeline_data.h"
#include "graphics_pipeline_builder.h"
#include "core/containers/arena_fixed_vector.h"
#include "core/containers/array.h"
#include "core/containers/inline_path.h"
#include "core/containers/map.h"
#include "core/containers/span.h"
#include "core/memory/concurrent_queue_traits.h"
#include "core/string_id.h"
#include "core/threading/semaphore.h"
#include "render/vulkan/vk_context.h"
#include "render/vulkan/vk_resources.h"

namespace Render
{
struct ResourceManager;
struct VulkanContext;

struct PipelineLoadRequest
{
    PipelineData* entry;
};

struct PipelineLoadComplete
{
    PipelineData* pipelineData;
    bool bSuccess;
};

class PipelineManager
{
public: // Thread-Safe
    void RequestReload() { bReloadRequested.store(true, std::memory_order_relaxed); }

    bool TryDequeueReloadedPipeline(StringID& out) { return reloadedPipelineQueue.try_dequeue(out); }

    bool TryDequeueFailedPipeline(StringID& out) { return failedPipelineQueue.try_dequeue(out); }

    /** Whoever services pipeline loads drains requests, pushes completions, and passes the semaphore its thread sleeps on. Set before RegisterPipelines; must outlive the last submission. */
    void SetLoadWorkSignal(Core::Semaphore* signal) { loadWorkSignal = signal; }

    bool TryDequeueLoadRequest(PipelineLoadRequest& out) { return loadRequestQueue.try_dequeue(out); }

    /** Puts back a request the servicer has no free slot for; it retries on its next pass. */
    void RequeueLoadRequest(const PipelineLoadRequest& request) { loadRequestQueue.enqueue(request); }

    void PushLoadComplete(const PipelineLoadComplete& complete) { loadCompleteQueue.enqueue(complete); }

    [[nodiscard]] int32_t GetRegisteredPipelineCount() const { return registeredComputeCount + registeredGraphicsCount; }

    /** Pipelines with a usable entry, so a hot reload does not count twice. */
    [[nodiscard]] int32_t GetLoadedPipelineCount() const { return loadedPipelineCount.load(std::memory_order_relaxed); }

    PipelineEntry GetPipelineEntrySnapshot(StringID pipelineId);

public:
    explicit PipelineManager(VulkanContext* context,
                             ResourceManager* resourceManager,
                             Core::TlsfAllocator& renderAlloc,
                             Core::TlsfAllocator& assetScratchAlloc,
                             const Core::Array<VkDescriptorSetLayout, 3>& globalLayouts);

    ~PipelineManager();

    PipelineManager(const PipelineManager&) = delete;

    PipelineManager& operator=(const PipelineManager&) = delete;

    void RegisterComputePipeline(StringID pipelineId, Core::Path shaderPath, const char* entryPoint, uint32_t pushConstantSize, PipelineCategory category);

    void RegisterLightingPipeline(StringID pipelineId, LightingShaderType type);

    void RegisterComputePipelineCustomLayout(StringID pipelineId, Core::Path shaderPath, const char* entryPoint, uint32_t pushConstantSize, PipelineCategory category,
                                             Core::Span<const VkDescriptorSetLayout> customLayouts);

    void RegisterGraphicsPipeline(StringID pipelineId, GraphicsPipelineBuilder& builder, uint32_t pushConstantSize, VkShaderStageFlags pushConstantStages, PipelineCategory category);

    const PipelineEntry* GetPipelineEntry(StringID pipelineId);

    void ReloadModified();

    void Update(uint32_t frameNumber);

    bool IsCategoryReady(PipelineCategory category) const;

    void RegisterPipelines();

    void LogRegistrationSummary();

#ifdef ENABLE_VULKAN_VALIDATION
    /**
     * Dumps per-pipeline shader executable statistics (VGPR/SGPR/LDS/occupancy/spills, as reported by the driver) to a plaintext file.
     * No-op unless VK_KHR_pipeline_executable_properties is enabled; pipelines must have been created with the capture-statistics flag.
     * @param outputPath
     */
    void DumpExecutableStats(const Core::Path& outputPath);
#endif

    VkPipelineLayout GetGlobalPipelineLayout() const { return globalPipelineLayout.handle; }

    VkPipelineCache GetPipelineCache() const { return pipelineCache; }

    Core::Span<const StringID> GetShadingPipelines() const { return Core::Span<const StringID>{shadingPipelines.Data(), shadingPipelines.Size()}; }

    /**
     * Output contract the lighting shader was registered with. Ids that are not registered lighting shaders report Default.
     * @param pipelineId
     */
    LightingShaderType GetLightingShaderType(StringID pipelineId) const;

    Core::Span<const LightingPipelineInfo> GetLightingPipelines() const { return Core::Span{lightingPipelines.Data(), lightingPipelines.Size()}; }

    /** Bucket index of a lighting shader. Unregistered ids report 0, matching GetLightingShaderType. */
    uint32_t GetLightingShaderIndex(StringID pipelineId) const;

    StringID ResolveLightingShaderForMode(StringID pipelineId, Render::LightingMode mode) const;

    /**
     * Lighting pipelines whose output contract matches the mode, in registration order. Anything outside this set is
     * rewritten to the mode's default by SanitizeViewFamily, so editor pickers should offer only these.
     * @param mode
     * @param arena backs the returned vector
     */
    Core::ArenaFixedVector<StringID> GetLightingPipelinesForMode(Render::LightingMode mode, Core::Arena& arena) const;

private:
    void SubmitPipelineLoad(PipelineData* data);

    void HandlePipelineCompletion(PipelineData& pipeline, bool bSuccess);

    template<typename PipelineMap>
    void CleanupRetiredPipelines(PipelineMap& pipelines)
    {
        for (auto [name, pipeline] : pipelines) {
            if (pipeline.retirementFrame != 0 && currentFrame > pipeline.retirementFrame) {
                if (pipeline.retiredEntry.pipeline != VK_NULL_HANDLE) {
                    vkDestroyPipeline(context->device, pipeline.retiredEntry.pipeline, context->HostAllocCallbacks());
                    pipeline.retiredEntry.pipeline = VK_NULL_HANDLE;
                }
                if (pipeline.retiredEntry.layout != VK_NULL_HANDLE) {
                    vkDestroyPipelineLayout(context->device, pipeline.retiredEntry.layout, context->HostAllocCallbacks());
                    pipeline.retiredEntry.layout = VK_NULL_HANDLE;
                }
                pipeline.retirementFrame = 0;
            }
        }
    }

private:
    // Non-Owning
    VulkanContext* context;
    ResourceManager* resourceManager;
    Core::TlsfAllocator* renderAlloc{nullptr};
    Core::TlsfAllocator* assetScratchAlloc{nullptr};
    Core::Semaphore* loadWorkSignal{nullptr};

    // Owning
    Core::Map<StringID, GraphicsPipelineData> graphicsPipelines;
    Core::Map<StringID, ComputePipelineData> computePipelines;

    // // Geometry pipelines
    Core::InlineVector<StringID, 128> shadingPipelines;
    Core::InlineVector<LightingPipelineInfo, 128> lightingPipelines;

    PipelineLayout globalPipelineLayout;

    uint32_t currentFrame;
    Core::Array<VkDescriptorSetLayout, 3> globalDescriptorSetLayouts;
    VkPipelineCache pipelineCache{VK_NULL_HANDLE};

    std::atomic<bool> bReloadRequested{false};
    std::mutex activeEntryMutex;
    Core::ConcurrentQueue<StringID> reloadedPipelineQueue;
    Core::ConcurrentQueue<StringID> failedPipelineQueue;
    Core::ConcurrentQueue<PipelineLoadRequest> loadRequestQueue;
    Core::ConcurrentQueue<PipelineLoadComplete> loadCompleteQueue;

    int32_t registeredComputeCount{0};
    int32_t registeredGraphicsCount{0};
    std::atomic<int32_t> loadedPipelineCount{0};

    int32_t pendingPipelineLogCount{0};
    std::chrono::steady_clock::time_point pipelineLastActivity{};

public:
    std::atomic<bool> bVerbosePipelineLoading{false};
};
} // Render

#endif //WILL_ENGINE_PIPELINE_MANAGER_H
