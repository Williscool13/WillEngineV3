//
// Created by William on 2025-12-18.
//

#ifndef WILL_ENGINE_ASSET_LOAD_TYPES_H
#define WILL_ENGINE_ASSET_LOAD_TYPES_H

#include <mutex>
#include <semaphore>

#include "asset_load_config.h"
#include "core/containers/array.h"
#include "core/containers/heap_array.h"
#include "core/containers/inline_vector.h"
#include "core/memory/tlsf_allocator.h"
#include "render/shaders/model_interop.h"
#include "render/vulkan/vk_resources.h"
#include "core/memory/linear_allocator.h"
#include "core/types/math.h"
#include "assets/resources/material/material.h"
#include "assets/resources/model/model_types.h"


namespace Assets
{
struct PhysicsColliderAsset;
struct SkinnedModel;
struct Font;
struct Cubemap;
struct TextureArray;
}

namespace Assets
{
class CubemapLoadSlot;
class TextureArrayLoadSlot;
class TextureLoadSlot;
class ProceduralTextureLoadSlot;
class StaticModelLoadSlot;
class ProceduralModelLoadSlot;
class PhysicsColliderLoadSlot;
class AudioLoadSlot;
class PipelineLoadSlot;
class FontCurveLoadSlot;
}

namespace Render
{
struct PipelineData;
struct VulkanContext;
}

namespace Assets
{
class UploadStaging
{
public:
    UploadStaging();

    ~UploadStaging();

    void Initialize(Render::VulkanContext* context, size_t stagingSize);

    void Destroy();

    /** 0 when no buffer is resident. */
    [[nodiscard]] uint64_t GetCapacity() const { return bStagingExists ? stagingAllocator.GetCapacity() : 0; }

    Core::LinearAllocator& GetStagingAllocator() { return stagingAllocator; }
    Render::AllocatedBuffer& GetStagingBuffer() { return stagingBuffer; }

private:
    bool bStagingExists{false};
    Render::AllocatedBuffer stagingBuffer{};
    Core::LinearAllocator stagingAllocator{1, "AssetUploadStaging"};
};

/** Pool of staging buffers sized to content (clamped to [MIN,MAX]), kept across checkouts so the common case allocates nothing.
 * Total resident capacity stays <= budgetBytes; growing past it evicts idle buffers least-recently-returned first.
 * CheckOut returns null when no slot fits the budget (caller requeues) and is dispatcher-thread only.
*/
class UploadStagingDepot
{
public:
    void Initialize(Render::VulkanContext* _context, uint64_t _budgetBytes);

    UploadStaging* CheckOut(uint64_t contentBytes);

    void Return(UploadStaging* staging);

    void SetBudgetBytes(uint64_t newBudget);

    /** No-op unless every slot has been returned. */
    void TrimIdle(uint64_t targetBytes);

    [[nodiscard]] bool CanTrim(uint64_t targetBytes) const;

private:
    using Evictions = Core::InlineVector<UploadStaging*, UPLOAD_STAGING_DEPOT_MAX>;

    void CollectEvictions(uint64_t targetBytes, Evictions& out);

    void DestroyAndRestore(const Evictions& evictions);

    Render::VulkanContext* context{nullptr};
    mutable std::mutex mutex;
    uint64_t budgetBytes{0};
    uint64_t residentBytes{0};
    Core::Array<UploadStaging, UPLOAD_STAGING_DEPOT_MAX> stagings{};
    Core::InlineVector<UploadStaging*, UPLOAD_STAGING_DEPOT_MAX> freeSlots{};
};

/**
 * Slot-owned command pool + buffer + fence. Each GPU-uploading slot creates its own at Initialize (one per queue family it submits to), resets it after each load, and destroys it in its dtor. Deterministic ownership, no contention.
 */
struct SubmitContext
{
    void Initialize(Render::VulkanContext* context, uint32_t queueFamily);

    void Reset(Render::VulkanContext* context);

    void Destroy(Render::VulkanContext* context);

    VkCommandPool pool{VK_NULL_HANDLE};
    VkCommandBuffer cmd{VK_NULL_HANDLE};
    VkFence fence{VK_NULL_HANDLE};
};

struct BLASTransients
{
    Core::HeapArray<VkAccelerationStructureGeometryKHR> geoms{};
    Core::HeapArray<uint32_t> primCounts{};
    Core::HeapArray<VkDeviceSize> scratchSizes{};
    Core::HeapArray<VkAccelerationStructureBuildGeometryInfoKHR> buildInfos{};
    Core::HeapArray<VkAccelerationStructureBuildRangeInfoKHR> ranges{};
    Core::HeapArray<const VkAccelerationStructureBuildRangeInfoKHR*> rangePtrs{};
};

struct UnpackedStaticModel
{
    Core::HeapArray<Assets::Vertex> vertices{};
    Core::HeapArray<uint32_t> indices{};
    // LOD 1-3
    Core::HeapArray<uint32_t> lodIndices{};
    Core::HeapArray<uint32_t> meshletVertices{};
    Core::HeapArray<uint8_t> meshletTriangles{};
    Core::HeapArray<Meshlet> meshlets{};
    Core::HeapArray<Primitive> primitives{};
    Core::HeapArray<Assets::Material> materials{};
    Core::HeapArray<Assets::MeshInformation> allMeshes{};
    Core::HeapArray<Assets::Node> nodes{};
};

using AudioSlotHandle = Core::Handle<AudioLoadSlot>;
using PipelineSlotHandle = Core::Handle<PipelineLoadSlot>;
using ModelSlotHandle = Core::Handle<StaticModelLoadSlot>;
using ProceduralModelSlotHandle = Core::Handle<ProceduralModelLoadSlot>;
using PhysicsColliderSlotHandle = Core::Handle<PhysicsColliderLoadSlot>;
using TextureSlotHandle = Core::Handle<TextureLoadSlot>;
using CubemapSlotHandle = Core::Handle<CubemapLoadSlot>;
using TextureArraySlotHandle = Core::Handle<TextureArrayLoadSlot>;
using ProceduralTextureSlotHandle = Core::Handle<ProceduralTextureLoadSlot>;
using FontCurveSlotHandle = Core::Handle<FontCurveLoadSlot>;

struct AudioLoadRequest
{
    Audio::WillAudio* audioEntry;
};

struct AudioLoadComplete
{
    Audio::WillAudio* audioEntry;
    bool bSuccess;
};

struct StaticModelLoadRequest
{
    // Only one non-null at a time
    Assets::StaticModel* model{nullptr};
    Assets::SkinnedModel* skinnedModel{nullptr};
};

struct StaticModelLoadComplete
{
    Assets::StaticModel* model;
    bool bSuccess;
};

struct SkinnedModelLoadComplete
{
    Assets::SkinnedModel* model;
    bool bSuccess;
};

struct PhysicsColliderLoadRequest
{
    Assets::PhysicsColliderAsset* collider;
};

struct PhysicsColliderLoadComplete
{
    Assets::PhysicsColliderAsset* collider;
    bool bSuccess;
};

struct TextureLoadRequest
{
    Assets::Texture* texture;
};

struct TextureLoadComplete
{
    Assets::Texture* texture;
    bool bSuccess;
};

struct CubemapLoadRequest
{
    Assets::Cubemap* cubemap;
};

struct CubemapLoadComplete
{
    Assets::Cubemap* cubemap;
    bool bSuccess;
};

struct TextureArrayLoadRequest
{
    Assets::TextureArray* textureArray;
};

struct TextureArrayLoadComplete
{
    Assets::TextureArray* textureArray;
    bool bSuccess;
};

struct SamplerLoadRequest
{
    Assets::Sampler* sampler;
};

struct SamplerLoadComplete
{
    Assets::Sampler* sampler;
    bool bSuccess;
};

struct FontCurveLoadRequest
{
    Assets::Font* font;
};

struct FontCurveLoadComplete
{
    Assets::Font* font;
    bool bSuccess;
};

struct ProceduralTextureLoadRequest
{
    Assets::Texture* texture;
    StringID pipelineId;
};

struct ProceduralTextureLoadComplete
{
    Assets::Texture* texture;
    bool bSuccess;
};
} // Assets

#endif //WILL_ENGINE_ASSET_LOAD_TYPES_H
