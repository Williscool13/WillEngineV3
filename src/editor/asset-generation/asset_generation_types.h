//
// Created by William on 2025-12-15.
//

#ifndef WILL_ENGINE_MODEL_GENERATION_TYPES_H
#define WILL_ENGINE_MODEL_GENERATION_TYPES_H

#include "core/containers/inline_string.h"
#include "core/containers/vector.h"
#include "assets/resources/material/material.h"
#include "assets/resources/model/model_types.h"
#include "assets/resources/model/skinned_model_format.h"
#include "assets/resources/model/static_model.h"
#include "assets/resources/sampler/sampler.h"

namespace Editor
{
constexpr uint32_t ASSET_GENERATOR_WORKER_COUNT = 16;
constexpr uint32_t MODEL_GENERATION_JOB_COUNT = 4;
constexpr uint32_t TEXTURE_GENERATION_JOB_COUNT = 4;
constexpr uint32_t ENVIRONMENT_MAP_GENERATION_JOB_COUNT = 1;
constexpr uint32_t FONT_GENERATION_JOB_COUNT = 2;
constexpr uint32_t TEXTURE_GENERATION_STAGING_BUFFER_SIZE = 64 * 1024 * 1024; // 64MB
constexpr uint32_t ENVIRONMENT_MAP_GENERATION_STAGING_BUFFER_SIZE = 128 * 1024 * 1024; // 128MB

static constexpr Core::Array<const char*, 32> ASSET_GENERATOR_WORKER_NAMES{
    "AssetGenerator0", "AssetGenerator1", "AssetGenerator2", "AssetGenerator3",
    "AssetGenerator4", "AssetGenerator5", "AssetGenerator6", "AssetGenerator7",
    "AssetGenerator8", "AssetGenerator9", "AssetGenerator10", "AssetGenerator11",
    "AssetGenerator12", "AssetGenerator13", "AssetGenerator14", "AssetGenerator15",
    "AssetGenerator16", "AssetGenerator17", "AssetGenerator18", "AssetGenerator19",
    "AssetGenerator20", "AssetGenerator21", "AssetGenerator22", "AssetGenerator23",
    "AssetGenerator24", "AssetGenerator25", "AssetGenerator26", "AssetGenerator27",
    "AssetGenerator28", "AssetGenerator29", "AssetGenerator30", "AssetGenerator31",
};

struct RawImage
{
    int32_t w;
    int32_t h;
    int32_t bpp;
    Core::HeapArray<uint8_t> data;
    Core::InlinePath<256> sourcePath;
};

/**
 * What a skinned model adds to its geometry; empty for a static model.
 */
struct RawSkin
{
    // One per vertex in RawStaticModel::vertices
    Core::Vector<Assets::SkinVertex> skinVertices{};
    // One per primitive
    Core::Vector<Assets::SkinnedPrimitiveRange> primitiveRanges{};
    Core::HeapArray<Assets::SkinJoint> joints{};
    Core::Vector<Assets::AnimationClip> clips{};
    Core::Vector<Assets::AnimationChannel> channels{};
    Core::Vector<float> keyTimes{};
    Core::Vector<float> keyValues{};

    void Init(Core::TlsfAllocator* alloc)
    {
        skinVertices = Core::Vector<Assets::SkinVertex>(alloc, Core::AllocTag::AssetModel);
        primitiveRanges = Core::Vector<Assets::SkinnedPrimitiveRange>(alloc, Core::AllocTag::AssetModel);
        clips = Core::Vector<Assets::AnimationClip>(alloc, Core::AllocTag::AssetModel);
        channels = Core::Vector<Assets::AnimationChannel>(alloc, Core::AllocTag::AssetModel);
        keyTimes = Core::Vector<float>(alloc, Core::AllocTag::AssetModel);
        keyValues = Core::Vector<float>(alloc, Core::AllocTag::AssetModel);
    }

    void Reset()
    {
        skinVertices = {};
        primitiveRanges = {};
        joints = {};
        clips = {};
        channels = {};
        keyTimes = {};
        keyValues = {};
    }
};

struct RawStaticModel
{
    Core::InlineString<128> name{};

    // Only used when writing model, during read-time it's already embedded in materials
    Core::HeapArray<Assets::SamplerDesc> samplerInfos{};
    Core::HeapArray<RawImage> images{};

    // Vector instead of HeapArray because this accumulates over all submeshes in a gltf, so we can't preallocate for all at the beginning.
    Core::Vector<Assets::Vertex> vertices{};
    Core::Vector<uint32_t> indices{};
    Core::Vector<uint32_t> meshletVertices{};
    Core::Vector<uint8_t> meshletTriangles{};
    Core::Vector<Meshlet> meshlets{};

    Core::HeapArray<Primitive> primitives{};
    Core::HeapArray<Assets::Material> materials{};

    Core::HeapArray<Assets::MeshInformation> allMeshes{};
    Core::HeapArray<Assets::Node> nodes{};

    Assets::ModelBounds modelBounds{};

    RawStaticModel() = default;

    RawStaticModel(const RawStaticModel&) = delete;

    RawStaticModel& operator=(const RawStaticModel&) = delete;

    RawStaticModel(RawStaticModel&&) noexcept = default;

    RawStaticModel& operator=(RawStaticModel&&) noexcept = default;

    void Init(Core::TlsfAllocator* alloc)
    {
        vertices = Core::Vector<Assets::Vertex>(alloc, Core::AllocTag::AssetModel);
        indices = Core::Vector<uint32_t>(alloc, Core::AllocTag::AssetModel);
        meshletVertices = Core::Vector<uint32_t>(alloc, Core::AllocTag::AssetModel);
        meshletTriangles = Core::Vector<uint8_t>(alloc, Core::AllocTag::AssetModel);
        meshlets = Core::Vector<Meshlet>(alloc, Core::AllocTag::AssetModel);
    }

    void Reset()
    {
        vertices = {};
        indices = {};
        meshletVertices = {};
        meshletTriangles = {};
        meshlets = {};
        samplerInfos = {};
        images = {};
        primitives = {};
        materials = {};
        allMeshes = {};
        nodes = {};
    }
};
} // Render

#endif //WILL_ENGINE_MODEL_GENERATION_TYPES_H
