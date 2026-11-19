//
// Created by William on 2025-12-23.
//

#ifndef WILL_ENGINE_STATIC_MODEL_LOAD_JOB_H
#define WILL_ENGINE_STATIC_MODEL_LOAD_JOB_H
#include <semaphore>
#include <TaskScheduler.h>

#include "assets/asset_load_types.h"
#include "assets/resources/model/skinned_model.h"
#include "core/containers/inline_function.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/memory/tlsf_allocator.h"
#include "render/vulkan/vk_resources.h"

namespace Core
{
class MemoryManager;
}

namespace enki
{
class TaskScheduler;
}

namespace Render
{
struct ResourceManager;
struct VulkanContext;
}

namespace Assets
{
/**
 * Loads a .wsmesh into a StaticModel, or a .wskmesh into a SkinnedModel
 */
class StaticModelLoadSlot
{
public:
    StaticModelLoadSlot();

    ~StaticModelLoadSlot();

    void Initialize(enki::TaskScheduler* _scheduler, Render::VulkanContext* _context, Render::ResourceManager* _resourceManager,
                    Core::MemoryManager* _memoryManager,
                    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* completionSignal, VkSemaphore signalSemaphore)> _requestTransferDispatchCallback,
                    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* completionSignal, VkSemaphore waitSemaphore)> _requestGraphicsDispatchCallback,
                    Core::InlineFunction<void(bool success, ModelSlotHandle modelSlotHandle)> _notifyCallback);

    void Launch(ModelSlotHandle _modelSlotHandle, UploadStaging* _uploadStaging, Assets::StaticModel* _outputModel);

    void Launch(ModelSlotHandle _modelSlotHandle, UploadStaging* _uploadStaging, Assets::SkinnedModel* _outputSkinnedModel);

    void Clear();

    bool LoadModelFromDisk();

    bool AllocateGPUResources();

    void PrepareUploadData();

    void UploadGeometry(VkCommandBuffer cmd, const Core::InlineFunction<void(bool)>& submitAndWait);
    /** @return false if the mega BLAS buffer ran out of space; the load must then fail (partial BLAS handles would be invalid downstream). */
    bool BuildBLAS(VkCommandBuffer cmd, const Core::InlineFunction<void(bool)>& submitAndWait);

    ModelSlotHandle modelSlotHandle{};

    // Only one is set while loading
    Assets::StaticModel* outputModel{nullptr};
    Assets::SkinnedModel* outputSkinnedModel{nullptr};
    UploadStaging* uploadStaging{nullptr};

private:
    void Start(ModelSlotHandle _modelSlotHandle, UploadStaging* _uploadStaging);

    bool ReadSkin(const WSkinnedModelHeader& header, Core::Span<const uint8_t> body);

    void LocalizeSkinnedIndices();

    [[nodiscard]] const char* TargetName() const;
    [[nodiscard]] const Core::Path& TargetSource() const;
    [[nodiscard]] StaticModelData& TargetData() const;
    [[nodiscard]] ModelBounds& TargetBounds() const;

    struct LoadModelTask : enki::ITaskSet
    {
        StaticModelLoadSlot* loadSlot{nullptr};

        explicit LoadModelTask() : ITaskSet(1)
        {
            m_Priority = enki::TASK_PRIORITY_LOW;
        }

        void ExecuteRange(enki::TaskSetPartition range, uint32_t threadNum) override;
    };

    LoadModelTask task{};
    enki::TaskScheduler* scheduler{nullptr};
    Core::MemoryManager* memoryManager{nullptr};
    Render::VulkanContext* context{nullptr};
    Render::ResourceManager* resourceManager{nullptr};
    SubmitContext transferSubmit{};
    SubmitContext graphicsSubmit{};
    VkSemaphore uploadCompleteSemaphore{VK_NULL_HANDLE};
    Render::AllocatedBuffer blasScratch{};

    UnpackedStaticModel rawData{};
    Core::HeapArray<uint8_t> skinStream{};
    SkinData rawSkin{};
    BLASTransients blasTransients{};

    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* doneSemaphore, VkSemaphore signalSemaphore)> _requestTransferDispatchCallback;
    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* doneSemaphore, VkSemaphore waitSemaphore)> _requestGraphicsDispatchCallback;
    Core::InlineFunction<void(bool success, ModelSlotHandle modelSlotHandle)> _notifyCallback;

};
} // Assets

#endif //WILL_ENGINE_STATIC_MODEL_LOAD_JOB_H
