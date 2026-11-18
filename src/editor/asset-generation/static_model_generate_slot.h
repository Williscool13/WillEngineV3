//
// Created by William on 2026-02-02.
//

#ifndef WILL_ENGINE_MODEL_GENERATE_TASK_H
#define WILL_ENGINE_MODEL_GENERATE_TASK_H

#include <cgltf/cgltf.h>
#include <TaskScheduler.h>

#include "asset_generation_types.h"
#include "assets/asset_load_types.h"
#include "core/containers/inline_function.h"

#include "core/containers/inline_path.h"
#include "core/containers/span.h"
#include "core/memory/memory_manager.h"
#include "assets/resources/model/model_types.h"

namespace Editor
{
class AssetGenerator;
struct StaticModelGenerationProgress;
struct AssetGeneratorImmediateParameters;

class StaticModelGenerateSlot
{
public:
    using ModelGenerateSlotHandle = Core::Handle<StaticModelGenerateSlot>;

    StaticModelGenerateSlot();

    ~StaticModelGenerateSlot();

    void Initialize(
        Core::MemoryManager* _memoryManager,
        enki::TaskScheduler* _scheduler,
        AssetGenerator* _generator,
        StaticModelGenerationProgress* _progress,
        Core::InlineFunction<void(bool success, ModelGenerateSlotHandle slotHandle)> notifyCallback
    );

    /**
     * @param bSkinned writes a .wskmesh: LOD0 only, no emissive or BLAS splits, plus the skin, skeleton and clips
     */
    void Launch(ModelGenerateSlotHandle slotHandle, const Core::Path& gltfPath, const Core::Path& outputPath, const Core::Path& textureOutputPath, uint64_t modelId, uint64_t contentVersion, bool bSkipExistingTextures,
                bool bSkinned);

    void Clear();

    Core::Path gltfPath;
    Core::Path outputPath;
    Core::Path textureOutputPath;
    uint64_t modelId{0};
    uint64_t contentVersion{1};
    bool bSkipExistingTextures{false};
    bool bSkinned{false};

private:
    struct GenerateTask : enki::ITaskSet
    {
        StaticModelGenerateSlot* taskSlot{nullptr};

        explicit GenerateTask() : ITaskSet(1)
        {
            m_Priority = enki::TASK_PRIORITY_LOW;
        }

        void ExecuteRange(enki::TaskSetPartition range, uint32_t threadNum) override;
    };

    bool LoadGltf();

    bool WriteStaticModel();

    /**
     * Every mesh must be skinned by the first skin, every primitive carry JOINTS_0 and WEIGHTS_0.
     */
    bool ValidateSkin(const cgltf_data& gltf) const;

    /**
     * After the nodes are sorted. @param oldToNew glTF node index to sorted index
     */
    void LoadSkin(const cgltf_data& gltf, Core::Span<const uint32_t> oldToNew);

    void LoadAnimations(const cgltf_data& gltf, Core::Span<const uint32_t> oldToNew);

    /**
     *
     * @param nodes
     * @param oldToNew used to remap animations so the nodes make sense.
     */
    void TopologicalSortNodes(Core::Span<Assets::Node> nodes, Core::Span<uint32_t> oldToNew);

    static VkFilter ExtractFilter(cgltf_filter_type filter);

    static VkFilter ExtractMinFilter(cgltf_filter_type filter);

    static VkSamplerMipmapMode ExtractMipmapMode(cgltf_filter_type filter);

    static VkSamplerAddressMode ExtractAddressMode(cgltf_wrap_mode wrap);

    /** @param specGlossImageIndex raw image index of the metal-rough map converted from this material's spec-gloss map, or -1 */
    static MaterialProperties ExtractMaterial(const cgltf_data& gltf, const cgltf_material& gltfMaterial, int32_t specGlossImageIndex);

    static void LoadTextureIndicesAndUV(const cgltf_texture_view& textureView, const cgltf_data& gltf, int& imageIndex, int& samplerIndex, glm::vec4& uvTransform);

    static Vec4 GenerateBoundingSphere(Core::Span<Assets::FullVertex> vertices);

    Core::MemoryManager* memoryManager{};
    enki::TaskScheduler* scheduler{};
    AssetGenerator* generator{};
    StaticModelGenerationProgress* progress{};

    Core::InlineFunction<void(bool success, ModelGenerateSlotHandle slotHandle)> _notifyCallback;

    ModelGenerateSlotHandle slotHandle = ModelGenerateSlotHandle::INVALID;
    GenerateTask task{};

    RawStaticModel rawModel;
    RawSkin rawSkin;
};
} // Render

#endif //WILL_ENGINE_MODEL_GENERATE_TASK_H
