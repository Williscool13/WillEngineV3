//
// Created by William on 2025-12-27.
//
#ifndef WILL_ENGINE_RENDER_GRAPH_H
#define WILL_ENGINE_RENDER_GRAPH_H

#include "core/containers/arena_fixed_map.h"
#include "core/containers/arena_fixed_vector.h"
#include "core/containers/array.h"
#include "core/containers/inline_function.h"
#include "core/containers/inline_vector.h"
#include "core/containers/vector.h"
#include "core/memory/arena.h"
#include "core/memory/handle_allocator.h"
#include "render/interface/render_interface.h"
#include "render/vulkan/vk_resources.h"
#include "render/render_config.h"
#include "render/vulkan/vk_gpu_timestamp_query.h"
#include "render_graph_resources.h"

namespace Render
{
struct ResourceManager;
class RenderPass;
struct TextureResource;
using TransientImageHandle = Core::Handle<TextureResource>;

struct RenderGraphAllocFns
{
    struct ImageAlloc { VkImage image; VmaAllocation allocation; };
    struct BufferAlloc { VkBuffer buffer; VmaAllocation allocation; void* mappedData; };

    static ImageAlloc DefaultCreateImage(const VulkanContext*, const VkImageCreateInfo&);
    static VkImageView DefaultCreateImageView(const VulkanContext*, const VkImageViewCreateInfo&);
    static void DefaultDestroyImage(const VulkanContext*, VkImage, VmaAllocation);
    static void DefaultDestroyImageView(const VulkanContext*, VkImageView);
    static BufferAlloc DefaultCreateBuffer(const VulkanContext*, const VkBufferCreateInfo&, const VmaAllocationCreateInfo&);
    static BufferAlloc DefaultCreateBufferAligned(const VulkanContext*, const VkBufferCreateInfo&, const VmaAllocationCreateInfo&, VkDeviceSize minAlignment);
    static void DefaultDestroyBuffer(const VulkanContext*, VkBuffer, VmaAllocation);
    static void DefaultDestroyAccelerationStructure(const VulkanContext*, VkAccelerationStructureKHR);
    static VkDeviceAddress DefaultGetBufferDeviceAddress(const VulkanContext*, VkBuffer);
    static void DefaultSetDebugName(const VulkanContext*, VkObjectType, uint64_t handle, const char* name);
    static void DefaultCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo*);
    static void DefaultCmdClearColorImage(VkCommandBuffer, VkImage, VkImageLayout, const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*);
    static void DefaultCmdClearDepthStencilImage(VkCommandBuffer, VkImage, VkImageLayout, const VkClearDepthStencilValue*, uint32_t, const VkImageSubresourceRange*);
    static void DefaultCmdBeginDebugUtilsLabel(VkCommandBuffer, const VkDebugUtilsLabelEXT*);
    static void DefaultCmdEndDebugUtilsLabel(VkCommandBuffer);

    Core::InlineFunction<ImageAlloc(const VulkanContext*, const VkImageCreateInfo&), 64> createImage{DefaultCreateImage};
    Core::InlineFunction<VkImageView(const VulkanContext*, const VkImageViewCreateInfo&), 64> createImageView{DefaultCreateImageView};
    Core::InlineFunction<void(const VulkanContext*, VkImage, VmaAllocation), 64> destroyImage{DefaultDestroyImage};
    Core::InlineFunction<void(const VulkanContext*, VkImageView), 64> destroyImageView{DefaultDestroyImageView};
    Core::InlineFunction<BufferAlloc(const VulkanContext*, const VkBufferCreateInfo&, const VmaAllocationCreateInfo&), 64> createBuffer{DefaultCreateBuffer};
    Core::InlineFunction<BufferAlloc(const VulkanContext*, const VkBufferCreateInfo&, const VmaAllocationCreateInfo&, VkDeviceSize), 64> createBufferAligned{DefaultCreateBufferAligned};
    Core::InlineFunction<void(const VulkanContext*, VkBuffer, VmaAllocation), 64> destroyBuffer{DefaultDestroyBuffer};
    Core::InlineFunction<void(const VulkanContext*, VkAccelerationStructureKHR), 64> destroyAccelerationStructure{DefaultDestroyAccelerationStructure};
    Core::InlineFunction<VkDeviceAddress(const VulkanContext*, VkBuffer), 64> getBufferDeviceAddress{DefaultGetBufferDeviceAddress};
    Core::InlineFunction<void(const VulkanContext*, VkObjectType, uint64_t, const char*), 64> setDebugName{DefaultSetDebugName};
    Core::InlineFunction<void(VkCommandBuffer, const VkDependencyInfo*), 64> cmdPipelineBarrier2{DefaultCmdPipelineBarrier2};
    Core::InlineFunction<void(VkCommandBuffer, VkImage, VkImageLayout, const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*), 64> cmdClearColorImage{DefaultCmdClearColorImage};
    Core::InlineFunction<void(VkCommandBuffer, VkImage, VkImageLayout, const VkClearDepthStencilValue*, uint32_t, const VkImageSubresourceRange*), 64> cmdClearDepthStencilImage{DefaultCmdClearDepthStencilImage};
    Core::InlineFunction<void(VkCommandBuffer, const VkDebugUtilsLabelEXT*), 64> cmdBeginDebugUtilsLabel{DefaultCmdBeginDebugUtilsLabel};
    Core::InlineFunction<void(VkCommandBuffer), 64> cmdEndDebugUtilsLabel{DefaultCmdEndDebugUtilsLabel};
    // When set, replaces the NeedsDescriptorWrite block for a physical; tests set it to a no-op
    Core::InlineFunction<void(PhysicalResource&), 64> writeDescriptors;
};

class RenderGraph
{
public:
    RenderGraph(VulkanContext* context, ResourceManager* resourceManager, Core::TlsfAllocator& alloc, Core::Arena& arena, RenderGraphAllocFns allocFns = {});

    ~RenderGraph();

public:
    /**
     * @param _currentFrameIndex
     * @param currentFrame
     * @param maxFramesUnused physical resources unused for this many frames are evicted
     */
    void FrameStartReset(uint32_t _currentFrameIndex, uint64_t currentFrame, uint64_t maxFramesUnused);

    void SetDebugLogging(bool enable)
    {
        if (enable && !bDebugLogging) {
            bDebugLogging = true;
            debugCaptureFramesLeft = 2;
        }
    }

    void SetForceGraphicsQueue(bool enable) { bForceGraphicsQueue = enable; }
    bool IsForceGraphicsQueue() const { return bForceGraphicsQueue; }
    void ClearGraphicsFrameStamps();

    void InvalidateAllViewportAssociated() { bDestroyViewportAssociated = true; }

    /** Drops every ring regardless of viewport flag; physicals age out normally. */
    void InvalidateAllVersioned() { bDropAllRings = true; }

    /** Drops rings backed by a viewport-scaled physical; physicals are kept. */
    void InvalidateViewportHistory() { bDropViewportRings = true; }

    void InvalidateAllSwapchainAssociated() { bRemoveSwapchainPhysicals = true; }

public:
    RDGTexture CreateTexture(StringID textureId, const TextureInfo& texInfo, std::optional<VkClearValue> clearValue = std::nullopt, bool bIsViewportScaled = false);

    RDGBuffer CreateBuffer(StringID bufferId, VkDeviceSize size, bool bIsViewportScaled = false, bool bCanAlias = true);
    RDGBuffer CreateBufferAligned(StringID bufferId, VkDeviceSize size, VkDeviceSize minAlignment, bool bIsViewportScaled = false, bool bCanAlias = true);

    RDGTexture ImportTexture(StringID textureId, VkImage image, VkImageView view, const TextureInfo& info, VkImageUsageFlags usage, VkImageLayout initialLayout, VkPipelineStageFlags2 initialStage,
                             VkImageLayout finalLayout, bool bIsSwapchain = false);


    /**
     * Imports a buffer with no barrier tracking; the caller is responsible for synchronization.
     * @param bufferId
     * @param buffer
     * @param address
     * @param info
     */
    RDGBuffer ImportBufferNoBarrier(StringID bufferId, VkBuffer buffer, VkDeviceAddress address, const BufferInfo& info);

    RDGBuffer ImportBuffer(StringID bufferId, VkBuffer buffer, VkDeviceAddress address, const BufferInfo& info, PipelineEvent initialState);

    /** Debug lookup by name, e.g. a resource picked in a visualizer. Invalid when nothing by that name was declared this frame. */
    [[nodiscard]] RDGTexture FindTexture(StringID textureId);

    [[nodiscard]] RDGBuffer FindBuffer(StringID bufferId);

public:
    /**
     * ResourceVersionID(name, age) is the version produced age versions earlier (1..depth). A ring not declared for a frame is dropped; a changed description resets it.
     * @param name
     * @param texInfo
     * @param depth 0..RDG_MAX_RING_DEPTH; 0 is the in-place case (Fresh once, then NoShiftReadWrite: one physical for life)
     * @param source see VersionSource
     * @param bIsViewportScaled
     * @param extraUsage usage the versions need beyond what this frame's passes declare on whatever produces them (a later consumer's sampled read, a copy source)
     * @param bConcurrent an async pass touches some version of this ring; every physical is created CONCURRENT and pinned GENERAL. Asserted if an undeclared ring is touched by async.
     * @param clearValue auto-clear for the bare name on frames it is produced
     */
    RDGTextureRing CreateVersionedTexture(StringID name, const TextureInfo& texInfo, uint32_t depth, VersionSource source, bool bIsViewportScaled = false, VkImageUsageFlags extraUsage = 0, bool bConcurrent = false,
                                          std::optional<VkClearValue> clearValue = std::nullopt);

    RDGBufferRing CreateVersionedBuffer(StringID name, VkDeviceSize size, uint32_t depth, VersionSource source, VkDeviceSize minAlignment = 0, VkBufferUsageFlags extraUsage = 0);

    RDGBufferRing CreateVersionedTLAS(StringID name, VkDeviceSize asSize, RenderCategory category = RenderCategory::Untagged);

    void EmplaceVersion(const RDGTextureRing& ring, RDGTexture source);

    void EmplaceVersion(const RDGBufferRing& ring, RDGBuffer source);

    /**
     * Age 0 stays pending on a shifting source until frame end, so it only means "produced before" on no-shift sources.
     * @returns true when that version holds a produced physical. Age 0 is pending on a shifting source until frame end, so it answers "was anything produced before" on the no-shift sources
     */
    [[nodiscard]] bool ResourceHasVersion(StringID name, uint32_t age);

    /**
     * True only for a produced age-0 version of exactly this size; redeclaring with another size drops it.
     * @returns true when the buffer ring holds a produced age-0 version of exactly this size; redeclaring with another size drops it.
     */
    [[nodiscard]] bool ResourceHasBufferVersion(StringID name, VkDeviceSize size);

public:
    RenderPass& AddPass(StringID passId, VkPipelineStageFlags2 stages, RenderCategory category);

public:
    [[nodiscard]] ResourceManager* GetResourceManager() const { return resourceManager; }

    VkImage GetImageHandle(RDGTexture texture);

    VkImageView GetImageViewHandle(RDGTexture texture);

    VkImageView GetImageViewMipHandle(RDGTexture texture, uint32_t mipLevel);

    VkImageView GetDepthOnlyImageViewHandle(RDGTexture texture);

    VkImageView GetStencilOnlyImageViewHandle(RDGTexture texture);

    const ResourceDimensions& GetImageDimensions(RDGTexture texture);

    VkImageAspectFlags GetImageAspect(RDGTexture texture);

    uint32_t GetSampledImageViewDescriptorIndex(RDGTexture texture);

    uint32_t GetStorageImageViewDescriptorIndex(RDGTexture texture, uint32_t mipLevel = 0);

    uint32_t GetDepthOnlySampledImageViewDescriptorIndex(RDGTexture texture);

    uint32_t GetStencilOnlyStorageImageViewDescriptorIndex(RDGTexture texture);

    VkBuffer GetBufferHandle(RDGBuffer buffer);

    VkDeviceAddress GetBufferAddress(RDGBuffer buffer);

    /** 0 for an invalid handle or a buffer without a physical. */
    VkDeviceAddress TryGetBufferAddress(RDGBuffer buffer);

    PipelineEvent GetBufferState(RDGBuffer buffer);

    VkAccelerationStructureKHR GetAccelerationStructureHandle(RDGBuffer tlas);

    uint32_t GetAccelerationStructureDescriptorIndex(RDGBuffer tlas);

    /**
     * When true the graph will not execute and the application is asked to shut down.
     * @return
     */
    [[nodiscard]] bool IsFrameCorrupted() const { return bFrameCorrupted; }

public:
    VRAMReport GenerateVramReport() const;

public:
    /** Passes reading a holder buffer also read what its producer referenced into it. */
    void ExpandResourceReferences();

    void AccumulateUsage();

    void BuildDependencyEdges();

    /** Pulls graph-synthesized upload passes into their consumer's async cut; rejects async passes that depend on a graphics pass. */
    void PropagateAsyncPasses();

    void TopologicalSortPasses();

    void AssignWaveIndices();

    void CalculateLifetimes();

    void PopulateAutoClearTextures();

    void AssignPhysicalResources(uint64_t currentFrame);

    /** Async writes need FRAME_BUFFER_COUNT frames since any graphics touch, reads since a graphics write, unless an async pass wrote it this frame or last touched it. */
    void ValidateAsyncHazards(uint64_t currentFrame);

    /** Call after Compile. */
    void PrecomputeBarriers(uint64_t currentFrame);

    /**
     * Call after CalculateLifetimes.
     * @param currentFrame
     */
    void Compile(uint64_t currentFrame);

    /**
     * @param uniformUploadCmd staged uploads, submitted before everything else
     * @param asyncCmd the async cut
     * @param preCutCmd graphics waves before the first one that depends on the async cut; submitted without waiting for it
     * @param cmd the remaining graphics waves, submitted waiting on the async cut
     */
    void Execute(VkCommandBuffer uniformUploadCmd, VkCommandBuffer asyncCmd, VkCommandBuffer preCutCmd, VkCommandBuffer cmd);

    [[nodiscard]] bool HasUniformUploads() const { return bHasUniformUploads; }

    /** Accumulated dst stages of the graphics accesses that depend on the async cut. */
    [[nodiscard]] VkPipelineStageFlags2 GetCrossCutWaitStageMask() const { return crossCutWaitStageMask; }

    /**
     * Call after Execute.
     * @param cmd
     * @param textureId
     */
    void PrepareSwapchain(VkCommandBuffer cmd, RDGTexture texture);

public:
    /**
     * Without resizable BAR the returned memory is staging and the copy is queued automatically. extraUsage exists because a persistent slot cannot take usage from pass declarations.
     * @param name
     * @param size
     * @param extraUsage usage beyond storage/device address/transfer, needed because a persistent slot cannot pick usage up from pass declarations
     */
    HostBufferMapping OpenHostBuffer(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage = 0);

    /** Only for buffers whose unwritten bytes must persist; a buffer rewritten in full every frame stays on OpenHostBuffer. */
    HostBufferWrite OpenHostBufferMirrored(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage = 0);

    /**
     * One buffer every frame in flight reads, instead of one per frame. A frame may only write bytes no frame in flight reads, so the import carries no state between frames.
     * Persists like OpenHostBufferMirrored.
     */
    HostBufferWrite OpenHostBufferShared(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage = 0);


public:
    UploadAllocation AllocateTransient(size_t size);

    [[nodiscard]] VkBuffer GetTransientUploadBuffer() const { return uploadArenas[currentFrameIndex].buffer; }

    [[nodiscard]] void* GetTransientUploadMapped() const { return uploadArenas[currentFrameIndex].mappedData; }

    [[nodiscard]] uint32_t GetCurrentFrameIndex() const { return currentFrameIndex; }

    [[nodiscard]] VkDeviceAddress GetTransientUploadAddress() const { return uploadArenas[currentFrameIndex].address; }

    /** The copy_regions pipeline, once per frame before recording; a null pipeline sends every staged upload through a full copy. */
    void SetCopyRegionsKernel(VkPipeline pipeline, VkPipelineLayout layout)
    {
        copyRegionsPipeline = pipeline;
        copyRegionsLayout = layout;
    }

public:
    [[nodiscard]] VkBuffer GetReadback() const { return meshletCountReadbacks[currentFrameIndex].buffer; }

    [[nodiscard]] ReadbackStruct* GetReadbackData() const { return static_cast<ReadbackStruct*>(meshletCountReadbacks[currentFrameIndex].mappedData); }

    /** Zeroes every frame slot's readback so frames recorded before a flush are not read back. The GPU must be idle. */
    void ClearReadbacks() const;

public:
    /** Reads the previous use of this frame-in-flight slot; call once per frame before Execute. */
    GPUProfileSnapshot CollectGPUProfile(uint32_t frameIndex);

private:
    void ValidatePassDeclaresTexture(uint32_t textureIndex);
    void ValidatePassDeclaresBuffer(uint32_t bufferIndex);

    void RetireBuffer(VkBuffer buffer, VmaAllocation allocation);

    void RegisterHostBuffer(StringID name, VkBufferUsageFlags usage);

    /**
     * @return true if the slot was reallocated, which clears its contents
     */
    bool EnsureHostBufferCapacity(StringID name, VkDeviceSize requiredSize);

    HostBuffer& GetHostBuffer(StringID name);

    HostBufferWrite OpenPersistentHostBuffer(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage, bool bShared);

    HostBufferSlots& GetHostBufferSlots(StringID name);

    /** A full copy takes its staging now; a tracked copy packs its regions, takes exactly their bytes plus a region table in AllocateHostBufferStaging, and runs copy_regions. */
    void QueueHostBufferStagingCopy(StringID name, VkDeviceSize size, bool bFullCopy);

    /** At the start of Compile, once every Write has landed and before anything records; staging growth after this would invalidate recorded copies. */
    void AllocateHostBufferStaging();

    void ImportHostBuffer(StringID name);
    const RenderPass* currentRecordingPass{};
    bool bFrameCorrupted{};

    VulkanContext* context;
    ResourceManager* resourceManager;
    Core::TlsfAllocator* alloc;
    Core::Arena* arena;
    RenderGraphAllocFns allocFns;

    Core::ArenaFixedVector<TextureResource> textures;
    Core::ArenaFixedMap<StringID, uint32_t> textureNameToIndex;

    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_TEXTURES> transientSampledImageHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_FLOAT4> transientStorageFloat4HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_FLOAT2> transientStorageFloat2HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_FLOAT> transientStorageFloatHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_UINT4> transientStorageUInt4HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_UINT2> transientStorageUInt2HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_UINT> transientStorageUIntHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_FLOAT2> transientSampledFloat2HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_FLOAT> transientSampledFloatHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_UINT4> transientSampledUInt4HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_UINT2> transientSampledUInt2HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_UINT> transientSampledUIntHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_MULTISAMPLED_IMAGE> transientMultisampledImageHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_MULTISAMPLED_UINT_IMAGE> transientMultisampledUIntImageHandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_SAMPLED_3D_FLOAT4> transientSampled3DFloat4HandleAllocator;
    Core::HandleAllocator<TextureResource, RDG_MAX_STORAGE_3D_FLOAT4> transientStorage3DFloat4HandleAllocator;
    Core::HandleAllocator<BufferResource, RDG_MAX_TLAS> transientASHandleAllocator;

    Core::ArenaFixedVector<BufferResource> buffers;
    Core::ArenaFixedMap<StringID, uint32_t> bufferNameToIndex;

    Core::Vector<PhysicalResource> physicalResources;

    Core::ArenaFixedVector<RenderPass*> passes;
    Core::ArenaFixedVector<RenderPass*> sortedPasses;
    Core::Vector<uint32_t> waveOffsets;

    uint32_t asyncPassCount{0};
    uint32_t asyncWaveCount{0};
    VkPipelineStageFlags2 crossCutWaitStageMask{0};
    uint32_t firstAsyncConsumerWave{UINT32_MAX};
    bool bHasUniformUploads{false};

    struct WaveBarrierRange
    {
        uint32_t preClearImageStart;
        uint32_t preClearImageCount;
        uint32_t imageStart;
        uint32_t imageCount;
        uint32_t bufferStart;
        uint32_t bufferCount;
    };
    Core::Vector<VkImageMemoryBarrier2> compiledImageBarriers;
    Core::Vector<VkBufferMemoryBarrier2> compiledBufferBarriers;
    Core::Vector<WaveBarrierRange> compiledWaveRanges;

    Core::Vector<ResourceRing> rings;

    uint32_t currentFrameIndex{0};
    VkPipeline copyRegionsPipeline{VK_NULL_HANDLE};
    VkPipelineLayout copyRegionsLayout{VK_NULL_HANDLE};
    Core::Array<TransientUploadArena, Render::FRAME_BUFFER_COUNT> uploadArenas{};
    Core::Array<TransientReadback, Render::FRAME_BUFFER_COUNT> meshletCountReadbacks{};
    Core::InlineVector<HostBufferSlots, 32> hostBuffers{};
    Core::InlineVector<RetiredBuffer, 32> retiredBuffers{};
    GPUTimestampQueryPool gpuTimestampQuery{};
    GPUProfileSnapshot lastGpuProfile{};

    bool bRemoveSwapchainPhysicals{false};
    bool bDestroyViewportAssociated{false};
    bool bDropAllRings{false};
    bool bDropViewportRings{false};

    bool bDebugLogging = false;
    bool bForceGraphicsQueue{false};
    uint32_t debugCaptureFramesLeft{0};
    uint32_t debugNameCounter{0};

private:
    TextureResource& ResolveTexture(RDGTexture texture);

    BufferResource& ResolveBuffer(RDGBuffer buffer);

    TextureResource* GetTexture(StringID imageId);

    void EmplaceVersion(StringID resourceDst, StringID resourceSrc);

    TextureResource* GetOrCreateTexture(StringID textureId);

    BufferResource* GetBuffer(StringID bufferId);

    BufferResource* GetOrCreateBuffer(StringID textureId);

    /**
     * Contents are lost; only the logical side is touched, ReconcileDetachedPhysicals fixes the physical side at compile time.
     * @param tex
     */
    void DetachTexture(TextureResource& tex) const;

    void DetachBuffer(BufferResource& buf) const;

    void ReconcileDetachedPhysicals();

private:
    ResourceRing* FindRing(StringID name);

    void ResetRing(ResourceRing& ring);

    void BindRingLogicals(ResourceRing& ring);

    template<typename T>
    RDGRing<T> MakeRingHandle(const ResourceRing& ring);

    /** Frame end: drops undeclared rings, refreshes image layouts, and captures the physical of a pending slot 0. */
    void CaptureRingVersions();

    void OnPhysicalRemoved(uint32_t physicalIndex);

private:

    void DestroyPhysicalResource(PhysicalResource& resource);

    void CreatePhysicalImage(PhysicalResource& resource, const ResourceDimensions& dim);

    void CreatePhysicalBuffer(PhysicalResource& resource, const ResourceDimensions& dim);

    void RecreateTransientArena(uint32_t frameIndex, size_t newSize);

    void LogImageBarrier(StringID textureId, const VkImageMemoryBarrier2& barrier, uint32_t physicalIndex) const;

    void LogBufferBarrier(StringID bufferId, VkAccessFlags2 access) const;

    void ExportGraphviz();

    static void AppendUsageChain(PhysicalResource& phys, StringID resourceId, bool bCanAlias, bool debugLogging);

#ifdef WDEBUG
public:
    void DumpTraceHistory() const;

private:
    struct TraceResource
    {
        StringID name;
        StringID firstPass;
        StringID lastPass;
        uint64_t handle{0};
        uint64_t address{0};
        uint64_t lastGraphicsFrame{RDG_FRAME_NEVER};
        uint32_t physicalIndex{0};
        uint16_t firstWave{0};
        uint16_t lastWave{0};
        bool bAsync{false};
        bool bImage{false};
    };

    struct TracePass
    {
        StringID name;
        uint16_t wave{0};
        bool bAsync{false};
    };

    struct TraceFrame
    {
        uint64_t frame{RDG_FRAME_NEVER};
        uint32_t markerFrame{0};
        uint32_t asyncWaveCount{0};
        VkPipelineStageFlags2 crossCutWaitStageMask{0};
        uint32_t passCount{0};
        uint32_t resourceCount{0};
        Core::Array<TracePass, RDG_MAX_PASSES> passes{};
        Core::Array<TraceResource, RDG_TRACE_MAX_RESOURCES> resources{};
    };

    void RecordTraceFrame(uint64_t currentFrame);

    Core::Array<TraceFrame, RDG_TRACE_FRAMES> traceHistory{};
    uint32_t traceHead{0};
#endif

    friend class RenderPass;
    friend class RenderGraphInspector;
};
} // Render

#endif //WILL_ENGINE_RENDER_GRAPH_H
