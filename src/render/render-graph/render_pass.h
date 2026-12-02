//
// Created by William on 2025-12-27.
//

#ifndef WILL_ENGINE_RENDER_PASS_H
#define WILL_ENGINE_RENDER_PASS_H
#include "render_graph.h"
#include <new>
#include <type_traits>

#include "core/containers/arena_vector.h"

namespace Render
{
struct TextureResource;

class RenderPass
{
public:
    struct ResourceReference
    {
        uint32_t holder;
        uint32_t target;
    };

    RenderPass(RenderGraph& renderGraph, StringID passId, VkPipelineStageFlags2 stages, RenderCategory category, Core::Arena* arena);

    // Textures
    RenderPass& WriteStorageImage(RDGTexture texture);
    RenderPass& WriteClearImage(RDGTexture texture);
    RenderPass& WriteBlitImage(RDGTexture texture);
    RenderPass& WriteCopyImage(RDGTexture texture);
    /** Color attachments have hard coded stage masks, so the pass does not need to specify stages for it. */
    RenderPass& WriteColorAttachment(RDGTexture texture);
    /** Depth attachments have hard coded stage masks, so the pass does not need to specify stages for it. */
    RenderPass& WriteDepthAttachment(RDGTexture texture);
    RenderPass& ReadWriteImage(RDGTexture texture);
    RenderPass& ReadDepthAttachment(RDGTexture texture);
    RenderPass& ReadStorageImage(RDGTexture texture);
    RenderPass& ReadSampledImage(RDGTexture texture);
    RenderPass& ReadBlitImage(RDGTexture texture);
    RenderPass& ReadCopyImage(RDGTexture texture);
    RenderPass& ReadWriteDepthAttachment(RDGTexture texture);

    // Buffers
    RenderPass& WriteBuffer(RDGBuffer buffer);
    RenderPass& WriteTransferBuffer(RDGBuffer buffer);
    RenderPass& ReadWriteBuffer(RDGBuffer buffer);
    RenderPass& ReadBuffer(RDGBuffer buffer);
    RenderPass& ReadIndexBuffer(RDGBuffer buffer);
    RenderPass& ReadTransferBuffer(RDGBuffer buffer);
    RenderPass& ReadIndirectBuffer(RDGBuffer buffer);
    RenderPass& ReadIndirectCountBuffer(RDGBuffer buffer);
    RenderPass& WriteTLASBuffer(RDGBuffer buffer);
    RenderPass& ReadTLASBuffer(RDGBuffer buffer);
    RenderPass& WriteScratchBuffer(RDGBuffer buffer);
    RenderPass& ReadASInputBuffer(RDGBuffer buffer);

    // References: holder (written by this pass) stores the target's descriptor index or address; passes reading holder also read target
    RenderPass& ReferenceSampledImage(RDGBuffer holder, RDGTexture texture);
    RenderPass& ReferenceBuffer(RDGBuffer holder, RDGBuffer buffer);

    RenderPass& AsyncCompute()
    {
        bAsyncCompute = true;
        return *this;
    }

    ~RenderPass()
    {
        if (executeDestroy) { executeDestroy(executeObj); }
    }

    RenderPass(const RenderPass&) = delete;

    RenderPass& operator=(const RenderPass&) = delete;

    template<typename F>
    RenderPass& Execute(F&& func)
    {
        using FD = std::decay_t<F>;
        if (executeDestroy) { executeDestroy(executeObj); }
        executeObj = new(graph.arena->AllocRaw(sizeof(FD), alignof(FD))) FD(std::forward<F>(func));
        executeInvoke = [](void* obj, VkCommandBuffer cmd, VulkanContext* context, RenderGraph& renderGraph) { (*static_cast<FD*>(obj))(cmd, context, renderGraph); };
        if constexpr (std::is_trivially_destructible_v<FD>) {
            executeDestroy = nullptr;
        }
        else {
            executeDestroy = [](void* obj) { static_cast<FD*>(obj)->~FD(); };
        }
        return *this;
    }

    /** Whether this pass declared any read/write on the given logical texture/buffer index*/
    [[nodiscard]] bool DeclaresTexture(uint32_t textureIndex) const;
    [[nodiscard]] bool DeclaresBuffer(uint32_t bufferIndex) const;
    [[nodiscard]] bool ReferencesTexture(uint32_t textureIndex) const;
    [[nodiscard]] bool ReferencesBuffer(uint32_t bufferIndex) const;

    StringID renderPassId;
    VkPipelineStageFlags2 stages;
    RenderCategory category{RenderCategory::Untagged};
    bool bAsyncCompute{false};
    bool bUniformUpload{false};

public: // DAG compile-time fields
    uint32_t passIndex{UINT_MAX};
    uint32_t waveIndex{0};
    uint32_t inDegree{0};
    Core::ArenaVector<uint32_t> inEdges;
    Core::ArenaVector<uint32_t> outEdges;

private:
    RenderGraph& graph;

    Core::ArenaVector<uint32_t> colorAttachments;
    uint32_t depthStencilAttachment{UINT_MAX};
    DepthAccessType depthAccessType{0};

    Core::ArenaVector<uint32_t> storageImageReads;
    Core::ArenaVector<uint32_t> storageImageWrites;
    Core::ArenaVector<uint32_t> sampledImageReads;
    Core::ArenaVector<uint32_t> imageReadWrite;
    Core::ArenaVector<uint32_t> clearImageWrites;
    Core::ArenaVector<uint32_t> blitImageReads;
    Core::ArenaVector<uint32_t> blitImageWrites;
    Core::ArenaVector<uint32_t> copyImageReads;
    Core::ArenaVector<uint32_t> copyImageWrites;

    Core::ArenaVector<uint32_t> bufferReads;
    Core::ArenaVector<uint32_t> bufferWrites;
    Core::ArenaVector<uint32_t> bufferReadWrite;
    Core::ArenaVector<uint32_t> bufferTransferReads;
    Core::ArenaVector<uint32_t> bufferTransferWrites;
    Core::ArenaVector<uint32_t> bufferIndexRead;
    Core::ArenaVector<uint32_t> bufferIndirectReads;
    Core::ArenaVector<uint32_t> bufferIndirectCountReads;
    Core::ArenaVector<uint32_t> bufferTLASWrites;
    Core::ArenaVector<uint32_t> bufferTLASReads;
    Core::ArenaVector<uint32_t> bufferScratchWrites;
    Core::ArenaVector<uint32_t> bufferASInputReads;

    Core::ArenaVector<uint32_t> autoClearTextures;

    Core::ArenaVector<ResourceReference> textureReferences;
    Core::ArenaVector<ResourceReference> bufferReferences;

    void* executeObj{nullptr};
    void (*executeInvoke)(void*, VkCommandBuffer, VulkanContext*, RenderGraph&){nullptr};
    void (*executeDestroy)(void*){nullptr};

    friend class RenderGraph;
    friend class RenderGraphInspector;
};
} // Render

#endif //WILL_ENGINE_RENDER_PASS_H
