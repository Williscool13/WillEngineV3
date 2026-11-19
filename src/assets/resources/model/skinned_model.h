//
// Created by William on 2026-11-19.
//

#ifndef WILL_ENGINE_SKINNED_MODEL_H
#define WILL_ENGINE_SKINNED_MODEL_H

#include "static_model.h"
#include "skinned_model_format.h"
#include "assets/ids/skinned_model_id.h"
#include "core/containers/heap_array.h"

namespace Assets
{
struct SkinData
{
    OffsetAllocator::Allocation skinAllocation{};
    uint32_t influences{4};
    Core::HeapArray<SkinnedPrimitiveRange> primitiveRanges{};
    Core::HeapArray<SkinJoint> joints{};
    Core::HeapArray<AnimationClip> clips{};
    Core::HeapArray<AnimationChannel> channels{};
    Core::HeapArray<float> keyTimes{};
    Core::HeapArray<float> keyValues{};

    SkinData() = default;

    SkinData(const SkinData&) = delete;

    SkinData& operator=(const SkinData&) = delete;

    SkinData(SkinData&&) noexcept = default;

    SkinData& operator=(SkinData&&) noexcept = default;

    void Reset(Render::ResourceManager* resourceManager);
};

struct SkinnedModel
{
public:
    enum class ModelLoadState
    {
        NotLoaded,
        Loaded,
        FailedToLoad
    };

public:
    SkinnedModel() = default;

    ~SkinnedModel() = default;

    SkinnedModel(const SkinnedModel&) = delete;

    SkinnedModel& operator=(const SkinnedModel&) = delete;

    SkinnedModel(SkinnedModel&&) noexcept = default;

    SkinnedModel& operator=(SkinnedModel&&) noexcept = default;

    // Populated by AssetManager, never changed
    Core::InlineString<128> name{};
    SkinnedModelHandle selfHandle;
    SkinnedModelID modelId{};
    ModelLoadState modelLoadState{ModelLoadState::NotLoaded};
    uint64_t acquireFrame{UINT64_MAX};
    Core::Path source{};
    uint64_t uncompressedBodySize{0};

    // Populated in AssetLoadThread
    StaticModelData modelData{};
    SkinData skin{};
    ModelBounds bounds{};
};
} // Assets

#endif //WILL_ENGINE_SKINNED_MODEL_H
