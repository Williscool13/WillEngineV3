//
// Created by William on 2025-12-27.
//

#include "render_graph.h"

#include <utility>
#include <bit>
#include <type_traits>
#include <cstring>

#include "render_graph_config.h"
#include "platform/file_utils.h"
#include "platform/paths.h"
#include "render_pass.h"
#include "core/containers/arena_array.h"
#include "core/containers/arena_string.h"
#include "core/containers/inline_queue.h"
#include "core/containers/inline_vector.h"
#include "core/math/math_helpers.h"
#include "utils/logging/engine_assert.h"
#include "utils/logging/log.h"
#include "render/resource_manager.h"
#include "render/shaders/common_interop.h"
#include "render/shaders/push_constant_interop.h"
#include "render/vulkan/vk_context.h"
#include "render/vulkan/vk_utils.h"
#include "tracy/Tracy.hpp"

namespace Render
{
RenderGraph::RenderGraph(VulkanContext* context, ResourceManager* resourceManager, Core::TlsfAllocator& alloc, Core::Arena& arena, RenderGraphAllocFns inAllocFns)
    : context(context),
      resourceManager(resourceManager),
      alloc(&alloc),
      arena(&arena),
      allocFns(std::move(inAllocFns)),
      physicalResources(&alloc, Core::AllocTag::Render, 256),
      waveOffsets(&alloc, Core::AllocTag::Render),
      compiledImageBarriers(&alloc, Core::AllocTag::Render),
      compiledBufferBarriers(&alloc, Core::AllocTag::Render),
      compiledWaveRanges(&alloc, Core::AllocTag::Render),
      rings(&alloc, Core::AllocTag::Render)
{
    ENGINE_ASSERT(Renderer, context != nullptr, "RenderGraph requires a valid VulkanContext");
    ENGINE_ASSERT(Renderer, context->allocator != nullptr, "RenderGraph requires an initialized VMA allocator");
    gpuTimestampQuery.Init(context);
    for (int32_t i = 0; i < uploadArenas.Size(); ++i) {
        VkBufferCreateInfo bufferInfo = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.usage = VK_BUFFER_USAGE_2_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT;
        bufferInfo.size = RDG_DEFAULT_UPLOAD_LINEAR_ALLOCATOR_SIZE;
        VmaAllocationCreateInfo vmaAllocInfo = {};
        vmaAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        vmaAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

        auto uploadAlloc = allocFns.createBuffer(context, bufferInfo, vmaAllocInfo);
        uploadArenas[i].buffer = uploadAlloc.buffer;
        uploadArenas[i].bufferAllocation = uploadAlloc.allocation;
        uploadArenas[i].mappedData = uploadAlloc.mappedData;
        uploadArenas[i].address = allocFns.getBufferDeviceAddress(context, uploadAlloc.buffer); {
            auto debugName = Core::InlineString<>("rdgFrameBufferUploader_");
            debugName.Append(i);
            allocFns.setDebugName(context, VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(uploadArenas[i].buffer), debugName.c_str());
        }

        bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT;
        vmaAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        vmaAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

        auto readbackAlloc = allocFns.createBuffer(context, bufferInfo, vmaAllocInfo);
        meshletCountReadbacks[i].buffer = readbackAlloc.buffer;
        meshletCountReadbacks[i].bufferAllocation = readbackAlloc.allocation;
        meshletCountReadbacks[i].mappedData = readbackAlloc.mappedData; {
            auto readbackDebugName = Core::InlineString("rdgReadbackBuffer__");
            readbackDebugName.Append(i);
            allocFns.setDebugName(context, VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(meshletCountReadbacks[i].buffer), readbackDebugName.c_str());
        }
    }
}

GPUProfileSnapshot RenderGraph::CollectGPUProfile(uint32_t frameIndex)
{
    lastGpuProfile = gpuTimestampQuery.Collect(context->device, frameIndex);
    return lastGpuProfile;
}

RenderGraph::~RenderGraph()
{
    gpuTimestampQuery.Destroy(context->device, context->HostAllocCallbacks());
    for (auto& phys : physicalResources) {
        DestroyPhysicalResource(phys);
    }
    for (auto& _arena : uploadArenas) {
        if (_arena.buffer != VK_NULL_HANDLE) {
            allocFns.destroyBuffer(context, _arena.buffer, _arena.bufferAllocation);
        }
    }
    for (auto& readback : meshletCountReadbacks) {
        if (readback.buffer != VK_NULL_HANDLE) {
            allocFns.destroyBuffer(context, readback.buffer, readback.bufferAllocation);
        }
    }
    for (auto& entry : hostBuffers) {
        for (auto& slot : entry.slots) {
            if (slot.buffer != VK_NULL_HANDLE) {
                allocFns.destroyBuffer(context, slot.buffer, slot.allocation);
            }
        }
    }
    for (auto& retired : retiredBuffers) {
        allocFns.destroyBuffer(context, retired.buffer, retired.allocation);
    }
}

RenderPass& RenderGraph::AddPass(StringID passId, VkPipelineStageFlags2 stages, RenderCategory category)
{
    auto* pass = new(arena->AllocRaw(sizeof(RenderPass), alignof(RenderPass))) RenderPass(*this, passId, stages, category, arena);
    passes.PushBack(pass);
    return *pass;
}

void RenderGraph::ExpandResourceReferences()
{
    Core::ArenaVector<RenderPass::ResourceReference> textureReferences(arena);
    Core::ArenaVector<RenderPass::ResourceReference> bufferReferences(arena);
    for (const auto& pass : passes) {
        for (const RenderPass::ResourceReference& ref : pass->textureReferences) { textureReferences.PushBack(ref); }
        for (const RenderPass::ResourceReference& ref : pass->bufferReferences) { bufferReferences.PushBack(ref); }
    }
    if (textureReferences.IsEmpty() && bufferReferences.IsEmpty()) {
        return;
    }

    for (const RenderPass::ResourceReference& ref : bufferReferences) {
        for (const RenderPass::ResourceReference& other : bufferReferences) {
            ENGINE_ASSERT(Renderer, other.holder != ref.target, "[RDG] Buffer '{}' is referenced from '{}' and itself holds references; references are one level deep", buffers[ref.target].bufferId.ToString(), buffers[ref.holder].bufferId.ToString());
        }
    }

    auto expand = [&](RenderPass& pass, uint32_t holder) {
        for (const RenderPass::ResourceReference& ref : textureReferences) {
            if (ref.holder == holder && !pass.DeclaresTexture(ref.target)) { pass.sampledImageReads.PushBack(ref.target); }
        }
        for (const RenderPass::ResourceReference& ref : bufferReferences) {
            if (ref.holder == holder && !pass.DeclaresBuffer(ref.target)) { pass.bufferReads.PushBack(ref.target); }
        }
    };
    for (const auto& pass : passes) {
        const size_t readCount = pass->bufferReads.Size();
        for (size_t i = 0; i < readCount; ++i) { expand(*pass, pass->bufferReads[i]); }
        for (const uint32_t holder : pass->bufferReadWrite) { expand(*pass, holder); }
    }
}

void RenderGraph::AccumulateUsage()
{
    for (auto& pass : passes) {
        for (const RenderPass::ResourceReference& ref : pass->textureReferences) {
            textures[ref.target].accumulatedUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }

        for (const RenderPass::ResourceReference& ref : pass->bufferReferences) {
            buffers[ref.target].accumulatedUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }
    }

    for (auto& pass : passes) {
        for (const uint32_t texIndex : pass->storageImageWrites) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
        }

        for (const uint32_t texIndex : pass->storageImageReads) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
        }

        for (const uint32_t texIndex : pass->sampledImageReads) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }

        for (const uint32_t texIndex : pass->imageReadWrite) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        }

        for (const uint32_t texIndex : pass->clearImageWrites) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }

        for (const uint32_t texIndex : pass->blitImageReads) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }

        for (const uint32_t texIndex : pass->blitImageWrites) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }

        for (const uint32_t texIndex : pass->copyImageReads) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }

        for (const uint32_t texIndex : pass->copyImageWrites) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }

        for (const uint32_t texIndex : pass->colorAttachments) {
            auto& tex = textures[texIndex];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }

        if (pass->depthStencilAttachment != UINT_MAX) {
            auto& tex = textures[pass->depthStencilAttachment];
            tex.accumulatedUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferWrites) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferReadWrite) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferReads) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferTransferWrites) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferTransferReads) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferIndexRead) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferIndirectReads) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferIndirectCountReads) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferTLASWrites) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferTLASReads) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferScratchWrites) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }

        for (const uint32_t bufIndex : pass->bufferASInputReads) {
            buffers[bufIndex].accumulatedUsage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }
    }

    for (auto& tex : textures) {
        if (tex.clear.has_value()) {
            tex.accumulatedUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }
    }
}

void RenderGraph::BuildDependencyEdges()
{
    struct TextureEpoch
    {
        uint32_t lastWriter = UINT32_MAX;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        Core::ArenaVector<uint32_t> readers; // active readers in the current layout epoch
        Core::ArenaVector<uint32_t> causes; // passes that established this epoch; new same-epoch readers get a RAW edge from each
    };

    struct BufferEpoch
    {
        uint32_t lastWriter = UINT32_MAX;
        Core::ArenaVector<uint32_t> readers;
    };

    auto texEpochs = Core::ArenaArray<TextureEpoch>(arena, RDG_MAX_TEXTURES);
    for (auto& t : texEpochs) {
        t.readers = Core::ArenaVector<uint32_t>(arena);
        t.causes = Core::ArenaVector<uint32_t>(arena);
    }

    auto bufEpochs = Core::ArenaArray<BufferEpoch>(arena, RDG_MAX_BUFFERS);
    for (auto& b : bufEpochs) { b.readers = Core::ArenaVector<uint32_t>(arena); }

    auto addEdge = [&](uint32_t from, uint32_t to) {
        passes[from]->outEdges.PushBack(to);
        passes[to]->inEdges.PushBack(from);
        passes[to]->inDegree++;
    };

    for (uint32_t passIdx = 0; passIdx < passes.Size(); passIdx++) {
        auto& pass = passes[passIdx];

        auto trackTexture = [&](Core::Span<uint32_t> indices, VkImageLayout targetLayout, bool isWrite) {
            for (uint32_t resIdx : indices) {
                auto& t = texEpochs[resIdx];

                if (isWrite) {
                    // WAR: every active reader must finish before this write.
                    for (uint32_t rdr : t.readers) { addEdge(rdr, passIdx); }
                    // WAW: the previous writer must finish before this write.
                    if (t.lastWriter != UINT32_MAX) { addEdge(t.lastWriter, passIdx); }
                    t.readers.Clear();
                    t.causes.Clear();
                    t.lastWriter = passIdx;
                    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
                }
                else if (!t.readers.IsEmpty() && t.layout == targetLayout) {
                    // Same epoch: RAW from whoever established this layout.
                    for (uint32_t cause : t.causes) { addEdge(cause, passIdx); }
                    t.readers.PushBack(passIdx);
                }
                else {
                    // New epoch (layout change, or first read after a write).
                    // Wait for all active readers of the old layout, or the last writer if no readers.
                    if (!t.readers.IsEmpty()) {
                        for (uint32_t rdr : t.readers) { addEdge(rdr, passIdx); }
                        t.causes.Clear();
                        for (uint32_t rdr : t.readers) { t.causes.PushBack(rdr); }
                    }
                    else if (t.lastWriter != UINT32_MAX) {
                        addEdge(t.lastWriter, passIdx);
                        t.causes.Clear();
                        t.causes.PushBack(t.lastWriter);
                    }
                    t.readers.Clear();
                    t.readers.PushBack(passIdx);
                    t.layout = targetLayout;
                }
            }
        };

        auto trackBuffer = [&](Core::Span<uint32_t> indices, bool isWrite) {
            for (uint32_t resIdx : indices) {
                auto& b = bufEpochs[resIdx];
                if (isWrite) {
                    // WAR: every active reader must finish before this write.
                    for (uint32_t rdr : b.readers) { addEdge(rdr, passIdx); }
                    // WAW: the previous writer must finish before this write.
                    if (b.lastWriter != UINT32_MAX) { addEdge(b.lastWriter, passIdx); }
                    b.readers.Clear();
                    b.lastWriter = passIdx;
                }
                else {
                    // RAW: must wait for the last writer.
                    if (b.lastWriter != UINT32_MAX) { addEdge(b.lastWriter, passIdx); }
                    b.readers.PushBack(passIdx);
                }
            }
        };

        // Textures
        trackTexture(pass->storageImageReads, VK_IMAGE_LAYOUT_GENERAL, false);
        trackTexture(pass->sampledImageReads, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
        trackTexture(pass->blitImageReads, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false);
        trackTexture(pass->copyImageReads, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false);
        trackTexture(pass->imageReadWrite, VK_IMAGE_LAYOUT_GENERAL, true);
        trackTexture(pass->clearImageWrites, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        trackTexture(pass->storageImageWrites, VK_IMAGE_LAYOUT_GENERAL, true);
        trackTexture(pass->blitImageWrites, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        trackTexture(pass->copyImageWrites, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        trackTexture(pass->colorAttachments, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true);

        if (pass->depthStencilAttachment != UINT_MAX) {
            uint32_t texIndex = pass->depthStencilAttachment;
            constexpr VkImageLayout depthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            const bool isWrite = (pass->depthAccessType & DepthAccessType::Write) != DepthAccessType::None;
            trackTexture(Core::Span{&texIndex, 1}, depthLayout, isWrite);
        }

        // Buffers
        trackBuffer(pass->bufferReads, false);
        trackBuffer(pass->bufferTransferReads, false);
        trackBuffer(pass->bufferIndexRead, false);
        trackBuffer(pass->bufferIndirectReads, false);
        trackBuffer(pass->bufferIndirectCountReads, false);
        trackBuffer(pass->bufferReadWrite, true);
        trackBuffer(pass->bufferWrites, true);
        trackBuffer(pass->bufferTransferWrites, true);
        trackBuffer(pass->bufferTLASWrites, true);
        trackBuffer(pass->bufferScratchWrites, true);
        trackBuffer(pass->bufferTLASReads, false);
        trackBuffer(pass->bufferASInputReads, false);
    }
}

void RenderGraph::PropagateAsyncPasses()
{
    bHasUniformUploads = false;
    for (const auto& pass : passes) {
        if (pass->category != RenderCategory::Upload || !pass->inEdges.IsEmpty()) { continue; }
        pass->bAsyncCompute = true;
        pass->bUniformUpload = true;
        bHasUniformUploads = true;
    }

    bool bChanged = true;
    while (bChanged) {
        bChanged = false;
        for (uint32_t passIdx = 0; passIdx < passes.Size(); passIdx++) {
            const auto& pass = passes[passIdx];
            if (!pass->bAsyncCompute) { continue; }
            for (const uint32_t predIdx : pass->inEdges) {
                auto& pred = passes[predIdx];
                if (pred->bAsyncCompute) { continue; }
                ENGINE_ASSERT(Renderer, pred->category == RenderCategory::Upload, "[RDG] Async pass '{}' depends on graphics pass '{}'; async passes may only consume CPU-written or prior-frame inputs", pass->renderPassId.ToString(), pred->renderPassId.ToString());
                pred->bAsyncCompute = true;
                bChanged = true;
            }
        }
    }

    for (const auto& pass : passes) {
        if (!pass->bAsyncCompute) { continue; }
        const bool bDeclaresAttachments = !pass->colorAttachments.IsEmpty() || pass->depthStencilAttachment != UINT_MAX;
        const bool bDeclaresTransferImages = !pass->clearImageWrites.IsEmpty() || !pass->blitImageReads.IsEmpty() || !pass->blitImageWrites.IsEmpty()
                                             || !pass->copyImageReads.IsEmpty() || !pass->copyImageWrites.IsEmpty();
        ENGINE_ASSERT(Renderer, !bDeclaresAttachments && !bDeclaresTransferImages, "[RDG] Async pass '{}' declares attachment or transfer image accesses; only storage and sampled images may cross the async cut", pass->renderPassId.ToString());
        for (auto& buf : buffers) {
            if (pass->DeclaresBuffer(buf.index)) {
                buf.bAsyncTouched = true;
                buf.bCanUseAliasedBuffer = false;
            }
        }
        auto markTexture = [&](uint32_t texIndex) {
            textures[texIndex].bAsyncTouched = true;
            textures[texIndex].bCanUseAliasedTexture = false;
        };
        for (const uint32_t texIndex : pass->storageImageWrites) { markTexture(texIndex); }
        for (const uint32_t texIndex : pass->storageImageReads) { markTexture(texIndex); }
        for (const uint32_t texIndex : pass->sampledImageReads) { markTexture(texIndex); }
        for (const uint32_t texIndex : pass->imageReadWrite) { markTexture(texIndex); }
    }

    if (bForceGraphicsQueue) {
        for (const auto& pass : passes) {
            pass->bAsyncCompute = false;
            pass->bUniformUpload = false;
        }
        bHasUniformUploads = false;
    }
}

void RenderGraph::ClearGraphicsFrameStamps()
{
    for (auto& phys : physicalResources) {
        phys.lastGraphicsFrame = RDG_FRAME_NEVER;
        phys.lastGraphicsWriteFrame = RDG_FRAME_NEVER;
    }
}

void RenderGraph::TopologicalSortPasses()
{
    Core::InlineQueue<uint32_t, RDG_MAX_PASSES> asyncZeroDegreeQueue;
    Core::InlineQueue<uint32_t, RDG_MAX_PASSES> zeroDegreeQueue;

    for (uint32_t passIdx = 0; passIdx < passes.Size(); passIdx++) {
        auto& pass = passes[passIdx];
        pass->passIndex = passIdx;
        if (pass->inDegree == 0) {
            if (pass->bAsyncCompute) {
                asyncZeroDegreeQueue.Push(passIdx);
            }
            else {
                zeroDegreeQueue.Push(passIdx);
            }
        }
    }

    // Kahn's Topolohical Sort
    auto drain = [&](Core::InlineQueue<uint32_t, RDG_MAX_PASSES>& queue) {
        while (queue.Size() > 0) {
            const uint32_t currPassIdx = queue.Pop();
            const auto& currPass = passes[currPassIdx];
            sortedPasses.PushBack(currPass);

            for (const uint32_t neighborIdx : currPass->outEdges) {
                passes[neighborIdx]->inDegree--;
                if (passes[neighborIdx]->inDegree == 0) {
                    if (passes[neighborIdx]->bAsyncCompute) {
                        asyncZeroDegreeQueue.Push(neighborIdx);
                    }
                    else {
                        zeroDegreeQueue.Push(neighborIdx);
                    }
                }
            }
        }
    };

    drain(asyncZeroDegreeQueue);
    asyncPassCount = static_cast<uint32_t>(sortedPasses.Size());
    drain(zeroDegreeQueue);

    ENGINE_ASSERT(Renderer, sortedPasses.Size() == passes.Size(), "Render graph cycle detected");
    ENGINE_ASSERT(Renderer, asyncZeroDegreeQueue.Size() == 0, "[RDG] Async pass became ready after the async cut was sealed");

    if (bDebugLogging) {
        LOG_INFO(Renderer, "=== RDG Topological Sort ===");
        for (uint32_t i = 0; i < sortedPasses.Size(); i++) {
            const RenderPass* pass = sortedPasses[i];
            LOG_INFO(Renderer, "  [{}] {} (was {})", i, pass->renderPassId.ToString(), pass->passIndex);
        }
    }

    AssignWaveIndices();

    if (bDebugLogging) {
        LOG_INFO(Renderer, "=== RDG Waves ===");
        for (uint32_t w = 0; w + 1 < waveOffsets.Size(); w++) {
            const uint32_t start = waveOffsets[w];
            const uint32_t end = waveOffsets[w + 1];
            LOG_INFO(Renderer, "  Wave {}:", w);
            for (uint32_t i = start; i < end; i++) {
                LOG_INFO(Renderer, "    [{}] {}", i, sortedPasses[i]->renderPassId.ToString());
            }
        }

        ExportGraphviz();
    }
}

void RenderGraph::AssignWaveIndices()
{
    waveOffsets.Clear();
    asyncWaveCount = 0;

    for (uint32_t i = 0; i < sortedPasses.Size(); i++) {
        RenderPass* pass = sortedPasses[i];
        pass->passIndex = i;

        uint32_t wave = 0;
        for (const uint32_t predIdx : pass->inEdges) {
            wave = std::max(wave, passes[predIdx]->waveIndex + 1);
        }
        if (pass->bAsyncCompute) {
            asyncWaveCount = std::max(asyncWaveCount, wave + 1);
        }
        else {
            wave = std::max(wave, asyncWaveCount);
        }
        pass->waveIndex = wave;

        if (wave >= waveOffsets.Size()) {
            waveOffsets.PushBack(i);
        }
    }
    waveOffsets.PushBack(static_cast<uint32_t>(sortedPasses.Size()));
}

void RenderGraph::CalculateLifetimes()
{
    for (uint32_t passIdx = 0; passIdx < sortedPasses.Size(); passIdx++) {
        auto& pass = sortedPasses[passIdx];

        auto UpdateTextureLifetime = [passIdx, &pass](TextureResource& tex) {
            tex.firstPass = std::min(tex.firstPass, passIdx);
            tex.lastPass = std::max(tex.lastPass, passIdx);
            tex.category |= pass->category;
        };

        auto UpdateBufferLifetime = [passIdx, &pass](BufferResource& buf) {
            buf.firstPass = std::min(buf.firstPass, passIdx);
            buf.lastPass = std::max(buf.lastPass, passIdx);
            buf.category |= pass->category;
        };

        for (const uint32_t texIndex : pass->storageImageWrites) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->storageImageReads) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->sampledImageReads) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->imageReadWrite) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->clearImageWrites) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->blitImageWrites) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->blitImageReads) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->copyImageReads) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->copyImageWrites) { UpdateTextureLifetime(textures[texIndex]); }
        for (const uint32_t texIndex : pass->colorAttachments) { UpdateTextureLifetime(textures[texIndex]); }
        if (pass->depthStencilAttachment != UINT_MAX) { UpdateTextureLifetime(textures[pass->depthStencilAttachment]); }

        for (const uint32_t bufIndex : pass->bufferReads) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferWrites) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferReadWrite) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferTransferReads) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferTransferWrites) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferIndexRead) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferIndirectReads) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferIndirectCountReads) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferASInputReads) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferTLASWrites) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferScratchWrites) { UpdateBufferLifetime(buffers[bufIndex]); }
        for (const uint32_t bufIndex : pass->bufferTLASReads) { UpdateBufferLifetime(buffers[bufIndex]); }
    }
}

void RenderGraph::PopulateAutoClearTextures()
{
    for (auto& tex : textures) {
        if (!tex.clear.has_value()) { continue; }
        if (tex.firstPass == UINT32_MAX) { continue; }
        ENGINE_ASSERT(Renderer, !sortedPasses[tex.firstPass]->bAsyncCompute, "[RDG] Texture '{}' has a clear value but is first used by async pass '{}'; clears may not cross the async cut", tex.textureId.ToString(), sortedPasses[tex.firstPass]->renderPassId.ToString());
        sortedPasses[tex.firstPass]->autoClearTextures.PushBack(tex.index);
    }
}

void RenderGraph::AssignPhysicalResources(uint64_t currentFrame)
{
    for (ResourceRing& ring : rings) {
        if (!ring.bDeclaredThisFrame) { continue; }

        // Do not let GC ever clear any ring physicals.
        for (uint32_t d = 0; d <= ring.depth; ++d) {
            if (ring.versions[d].IsValid()) { physicalResources[ring.versions[d].physicalIndex].lastUsedFrame = currentFrame; }
        }

        if (ring.emplaceSource.IsValid()) {
            if (ring.bImage) { if (TextureResource* src = GetTexture(ring.emplaceSource)) { src->bCanUseAliasedTexture = false; } }
            else if (BufferResource* src = GetBuffer(ring.emplaceSource)) { src->bCanUseAliasedBuffer = false; }
        }

#ifdef WDEBUG
        {
            bool bWritten = false;
            if (ring.bImage) { if (const TextureResource* tex = GetTexture(ring.name)) { bWritten = tex->bWrittenThisFrame; } }
            else if (const BufferResource* buf = GetBuffer(ring.name)) { bWritten = buf->bWrittenThisFrame; }
            switch (ring.source) {
                case VersionSource::Fresh:
                    if (!bWritten) {
                        LOG_ERROR(Renderer, "[RDG] Versioned '{}' declared Fresh but no pass writes it this frame; the version will be missing", ring.name.ToString());
                    }
                    break;
                case VersionSource::Emplaced:
                    if (!ring.emplaceSource.IsValid()) {
                        LOG_ERROR(Renderer, "[RDG] Versioned '{}' declared Emplaced but EmplaceVersion was never called; the version will be missing", ring.name.ToString());
                    }
                    break;
                case VersionSource::NoShiftReadOnly:
                    ENGINE_ASSERT(Renderer, !bWritten, "[RDG] Versioned '{}' declared NoShiftReadOnly but a pass writes it", ring.name.ToString());
                    break;
                case VersionSource::NoShiftReadWrite:
                    break;
            }
        }
#endif
    }

    ReconcileDetachedPhysicals();

    for (auto& tex : textures) {
        if (tex.accumulatedUsage == 0) {
            if (bDebugLogging && !tex.HasPhysical()) {
                LOG_WARN(Renderer, "Texture '{}' created but never used", tex.textureId.ToString());
            }
            continue;
        }
        if (!tex.HasPhysical()) {
            // Build desired dimensions for this texture
            ResourceDimensions desiredDim;
            ENGINE_ASSERT(Renderer, tex.textureInfo.format != VK_FORMAT_UNDEFINED, "[RDG] Texture '{}' is used by a pass but was never declared this frame", tex.textureId.ToString());
            desiredDim.type = ResourceDimensions::Type::Image;
            desiredDim.format = tex.textureInfo.format;
            desiredDim.width = tex.textureInfo.width;
            desiredDim.height = tex.textureInfo.height;
            desiredDim.depth = tex.textureInfo.depth;
            desiredDim.levels = tex.textureInfo.mipLevels;
            desiredDim.layers = 1;
            desiredDim.samples = 1;
            desiredDim.imageUsage = tex.accumulatedUsage;
            desiredDim.bConcurrent = tex.bAsyncTouched;
            desiredDim.resourceId = tex.textureId;

            // Try to find existing physical resource with matching dimensions
            bool foundAlias = false;
            for (uint32_t i = 0; i < physicalResources.Size(); i++) {
                auto& phys = physicalResources[i];
                if (phys.bIsImported) { continue; }
                if (!phys.bCanAlias) { continue; }
                if (phys.dimensions != desiredDim) { continue; }

                // Cross-frame resources can't alias at all.
                // Well, not strictly true. If a texture is carried over to next frame, it can be aliased if the other use is before the texture's first pass.
                // But we can't reasonably infer that information from the current frame, so we will reject cross-frame aliasing.
                if (!tex.bCanUseAliasedTexture && !phys.logicalResourceIndices.IsEmpty()) {
                    continue;
                }

                // Async passes may not touch memory graphics used within the frames still in flight.
                if (tex.bAsyncTouched && RdgFrameInFlight(currentFrame, phys.lastGraphicsFrame)) {
                    continue;
                }

                // If already allocated, must be superset (greedy first-fit search)
                if (phys.IsAllocated()) {
                    if ((phys.dimensions.imageUsage & tex.accumulatedUsage) != tex.accumulatedUsage) {
                        continue;
                    }
                }

                bool canAlias = true;
                for (uint32_t logicalIdx : phys.logicalResourceIndices) {
                    auto& existing = textures[logicalIdx];

                    bool passOverlap = !(tex.lastPass < existing.firstPass || existing.lastPass < tex.firstPass);
                    bool waveOverlap = false;
                    if (tex.firstPass != UINT32_MAX && tex.lastPass != UINT32_MAX && existing.firstPass != UINT32_MAX && existing.lastPass != UINT32_MAX) {
                        uint32_t texFirstWave = sortedPasses[tex.firstPass]->waveIndex;
                        uint32_t texLastWave = sortedPasses[tex.lastPass]->waveIndex;
                        uint32_t existingFirstWave = sortedPasses[existing.firstPass]->waveIndex;
                        uint32_t existingLastWave = sortedPasses[existing.lastPass]->waveIndex;
                        waveOverlap = !(texLastWave < existingFirstWave || existingLastWave < texFirstWave);
                    }

                    if (passOverlap || waveOverlap) {
                        canAlias = false;
                        break;
                    }
                }

                if (canAlias) {
                    tex.physicalIndex = i;
                    if (!phys.IsAllocated()) {
                        phys.dimensions.imageUsage |= tex.accumulatedUsage;
                    }
                    phys.logicalResourceIndices.PushBack(tex.index);
                    phys.bCanAlias = tex.bCanUseAliasedTexture;
                    phys.bIsViewportScaled |= tex.bIsViewportScaled;
                    phys.category |= tex.category;
                    AppendUsageChain(phys, tex.textureId, tex.bCanUseAliasedTexture, bDebugLogging);
                    foundAlias = true;
                    break;
                }
            }

            if (!foundAlias) {
                // No alias found, allocate new physical resource
                tex.physicalIndex = physicalResources.Size();
                physicalResources.EmplaceBack();
                auto& newPhys = physicalResources.Back();
                newPhys.dimensions = desiredDim;
                newPhys.logicalResourceIndices.PushBack(tex.index);
                newPhys.bCanAlias = tex.bCanUseAliasedTexture;
                newPhys.bIsViewportScaled = tex.bIsViewportScaled;
                newPhys.category = tex.category;
                AppendUsageChain(newPhys, tex.textureId, tex.bCanUseAliasedTexture, bDebugLogging);
            }
        }
    }

    for (auto& tex : textures) {
        if (tex.accumulatedUsage == 0) { continue; }

        auto& phys = physicalResources[tex.physicalIndex];
        if (!phys.IsAllocated() && tex.textureInfo.format != VK_FORMAT_UNDEFINED) {
            CreatePhysicalImage(phys, phys.dimensions);
        }
        ENGINE_ASSERT(Renderer, !tex.bAsyncTouched || phys.dimensions.bConcurrent, "[RDG] Texture '{}' is async-touched but its physical was created EXCLUSIVE", tex.textureId.ToString());
        phys.lastUsedFrame = currentFrame;
    }

    for (auto& buf : buffers) {
        if (buf.accumulatedUsage == 0) {
            if (bDebugLogging && !buf.HasPhysical()) {
                LOG_WARN(Renderer, "Buffer '{}' created but never used", buf.bufferId.ToString());
            }
            continue;
        }

        if (!buf.HasPhysical()) {
            ResourceDimensions desiredDim;
            desiredDim.type = buf.bIsAccelerationStructure ? ResourceDimensions::Type::AccelerationStructure : ResourceDimensions::Type::Buffer;
            desiredDim.bufferSize = buf.bufferInfo.size;
            desiredDim.bufferUsage = buf.accumulatedUsage;
            desiredDim.bufferMinAlignment = buf.minAlignment;
            desiredDim.resourceId = buf.bufferId;

            bool foundAlias = false;
            for (uint32_t i = 0; i < physicalResources.Size(); i++) {
                auto& phys = physicalResources[i];

                if (phys.bIsImported) { continue; }
                if (!phys.bCanAlias) { continue; }
                if (!phys.dimensions.IsBuffer()) { continue; }

                if (phys.dimensions.bufferSize != desiredDim.bufferSize) { continue; }
                if (phys.dimensions.bufferMinAlignment != desiredDim.bufferMinAlignment) { continue; }

                // Cross-frame resources can't alias at all.
                if (!buf.bCanUseAliasedBuffer && !phys.logicalResourceIndices.IsEmpty()) {
                    continue;
                }

                // Async passes may not touch memory graphics used within the frames still in flight.
                if (buf.bAsyncTouched && RdgFrameInFlight(currentFrame, phys.lastGraphicsFrame)) {
                    continue;
                }

                // If already allocated, must be superset (greedy search)
                if (phys.IsAllocated()) {
                    if ((phys.dimensions.bufferUsage & buf.accumulatedUsage) != buf.accumulatedUsage) {
                        continue;
                    }
                }

                bool canAlias = true;
                for (uint32_t logicalIdx : phys.logicalResourceIndices) {
                    auto& existing = buffers[logicalIdx];

                    bool passOverlap = !(buf.lastPass < existing.firstPass || existing.lastPass < buf.firstPass);
                    bool waveOverlap = false;
                    if (buf.firstPass != UINT32_MAX && buf.lastPass != UINT32_MAX && existing.firstPass != UINT32_MAX && existing.lastPass != UINT32_MAX) {
                        uint32_t bufFirstWave = sortedPasses[buf.firstPass]->waveIndex;
                        uint32_t bufLastWave = sortedPasses[buf.lastPass]->waveIndex;
                        uint32_t existingFirstWave = sortedPasses[existing.firstPass]->waveIndex;
                        uint32_t existingLastWave = sortedPasses[existing.lastPass]->waveIndex;
                        waveOverlap = !(bufLastWave < existingFirstWave || existingLastWave < bufFirstWave);
                    }

                    if (passOverlap || waveOverlap) {
                        canAlias = false;
                        break;
                    }
                }

                if (canAlias) {
                    buf.physicalIndex = i;
                    phys.logicalResourceIndices.PushBack(buf.index);
                    if (!phys.IsAllocated()) {
                        phys.dimensions.bufferUsage |= buf.accumulatedUsage;
                    }
                    phys.bCanAlias = buf.bCanUseAliasedBuffer;
                    phys.bIsViewportScaled |= buf.bIsViewportScaled;
                    phys.category |= buf.category;
                    AppendUsageChain(phys, buf.bufferId, buf.bCanUseAliasedBuffer, bDebugLogging);
                    foundAlias = true;
                    break;
                }
            }

            if (!foundAlias) {
                buf.physicalIndex = physicalResources.Size();
                physicalResources.EmplaceBack();
                auto& newPhys = physicalResources.Back();
                newPhys.dimensions = desiredDim;
                newPhys.logicalResourceIndices.PushBack(buf.index);
                newPhys.bCanAlias = buf.bCanUseAliasedBuffer;
                newPhys.bIsViewportScaled = buf.bIsViewportScaled;
                newPhys.category = buf.category;
                AppendUsageChain(newPhys, buf.bufferId, buf.bCanUseAliasedBuffer, bDebugLogging);
            }
        }
    }

    for (auto& buf : buffers) {
        if (buf.accumulatedUsage == 0) { continue; }

        auto& phys = physicalResources[buf.physicalIndex];
        if (!phys.IsAllocated() && buf.bufferInfo.size > 0) {
            CreatePhysicalBuffer(phys, phys.dimensions);
        }
        phys.lastUsedFrame = currentFrame;
    }

    for (auto& phys : physicalResources) {
        if (phys.NeedsDescriptorWrite() && phys.imageView != VK_NULL_HANDLE) {
            if (allocFns.writeDescriptors) {
                allocFns.writeDescriptors(phys);
                phys.descriptorWritten = true;
                continue;
            }
            if (phys.dimensions.Is3D()) {
                if ((phys.dimensions.imageUsage & VK_IMAGE_USAGE_SAMPLED_BIT) == VK_IMAGE_USAGE_SAMPLED_BIT) {
                    phys.sampledDescriptorHandle = transientSampled3DFloat4HandleAllocator.Add();
                    ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (3D Float4)");
                    resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampled3DFloat4Descriptor(
                        phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                    );
                }
                if ((phys.dimensions.imageUsage & VK_IMAGE_USAGE_STORAGE_BIT) == VK_IMAGE_USAGE_STORAGE_BIT) {
                    for (uint32_t mip = 0; mip < phys.dimensions.levels; ++mip) {
                        phys.storageMipDescriptorHandles[mip] = transientStorage3DFloat4HandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (3D Float4)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorage3DFloat4Descriptor(
                            phys.storageMipDescriptorHandles[mip].index,
                            {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                        );
                    }
                }
                phys.descriptorWritten = true;
                continue;
            }
            if ((phys.dimensions.imageUsage & VK_IMAGE_USAGE_SAMPLED_BIT) == VK_IMAGE_USAGE_SAMPLED_BIT) {
                ImageChannelType sampledChannelType = GetImageChannelType(phys.dimensions.format, phys.aspect);
                switch (sampledChannelType) {
                    case ImageChannelType::Float4:
                        phys.sampledDescriptorHandle = transientSampledImageHandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (Float4)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledImageDescriptor(
                            phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                        );
                        break;
                    case ImageChannelType::Float2:
                        phys.sampledDescriptorHandle = transientSampledFloat2HandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (Float2)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledFloat2Descriptor(
                            phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                        );
                        break;
                    case ImageChannelType::Float:
                        phys.sampledDescriptorHandle = transientSampledFloatHandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (Float)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledFloatDescriptor(
                            phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                        );
                        break;
                    case ImageChannelType::UInt4:
                        phys.sampledDescriptorHandle = transientSampledUInt4HandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (UInt4)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledUInt4Descriptor(
                            phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                        );
                        break;
                    case ImageChannelType::UInt2:
                        phys.sampledDescriptorHandle = transientSampledUInt2HandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (UInt2)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledUInt2Descriptor(
                            phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                        );
                        break;
                    case ImageChannelType::UInt:
                        phys.sampledDescriptorHandle = transientSampledUIntHandleAllocator.Add();
                        ENGINE_ASSERT(Renderer, phys.sampledDescriptorHandle.IsValid(), "Sampled descriptor handle pool exhausted (UInt)");
                        resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledUIntDescriptor(
                            phys.sampledDescriptorHandle.index, {nullptr, phys.imageView, VK_IMAGE_LAYOUT_GENERAL}
                        );
                        break;
                }
            }

            if (phys.depthOnlyView != VK_NULL_HANDLE) {
                phys.depthOnlyDescriptorHandle = transientSampledFloatHandleAllocator.Add();
                ENGINE_ASSERT(Renderer, phys.depthOnlyDescriptorHandle.IsValid(), "Depth-only descriptor handle pool exhausted");
                resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledFloatDescriptor(
                    phys.depthOnlyDescriptorHandle.index, {nullptr, phys.depthOnlyView, VK_IMAGE_LAYOUT_GENERAL}
                );
            }

            if (phys.stencilOnlyView != VK_NULL_HANDLE) {
                phys.stencilOnlyDescriptorHandle = transientSampledUIntHandleAllocator.Add();
                ENGINE_ASSERT(Renderer, phys.stencilOnlyDescriptorHandle.IsValid(), "Stencil-only descriptor handle pool exhausted");
                resourceManager->bindlessRDGTransientDescriptorBuffer.WriteSampledUIntDescriptor(
                    phys.stencilOnlyDescriptorHandle.index,
                    {nullptr, phys.stencilOnlyView, VK_IMAGE_LAYOUT_GENERAL}
                );
            }

            if ((phys.dimensions.imageUsage & VK_IMAGE_USAGE_STORAGE_BIT) == VK_IMAGE_USAGE_STORAGE_BIT) {
                ImageChannelType storageType = GetImageChannelType(phys.dimensions.format, phys.aspect);
                for (uint32_t mip = 0; mip < phys.dimensions.levels; ++mip) {
                    switch (storageType) {
                        case ImageChannelType::Float4:
                        {
                            phys.storageMipDescriptorHandles[mip] = transientStorageFloat4HandleAllocator.Add();
                            ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (Float4)");
                            resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorageFloat4Descriptor(
                                phys.storageMipDescriptorHandles[mip].index,
                                {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                            );
                            break;
                        }
                        case ImageChannelType::Float2:
                        {
                            phys.storageMipDescriptorHandles[mip] = transientStorageFloat2HandleAllocator.Add();
                            ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (Float2)");
                            resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorageFloat2Descriptor(
                                phys.storageMipDescriptorHandles[mip].index,
                                {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                            );
                            break;
                        }
                        case ImageChannelType::Float:
                        {
                            phys.storageMipDescriptorHandles[mip] = transientStorageFloatHandleAllocator.Add();
                            ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (Float)");
                            resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorageFloatDescriptor(
                                phys.storageMipDescriptorHandles[mip].index,
                                {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                            );
                            break;
                        }
                        case ImageChannelType::UInt4:
                        {
                            phys.storageMipDescriptorHandles[mip] = transientStorageUInt4HandleAllocator.Add();
                            ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (UInt4)");
                            resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorageUInt4Descriptor(
                                phys.storageMipDescriptorHandles[mip].index,
                                {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                            );
                            break;
                        }
                        case ImageChannelType::UInt2:
                        {
                            phys.storageMipDescriptorHandles[mip] = transientStorageUInt2HandleAllocator.Add();
                            ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (UInt2)");
                            resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorageUInt2Descriptor(
                                phys.storageMipDescriptorHandles[mip].index,
                                {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                            );
                            break;
                        }
                        case ImageChannelType::UInt:
                        {
                            phys.storageMipDescriptorHandles[mip] = transientStorageUIntHandleAllocator.Add();
                            ENGINE_ASSERT(Renderer, phys.storageMipDescriptorHandles[mip].IsValid(), "Storage mip descriptor handle pool exhausted (UInt)");
                            resourceManager->bindlessRDGTransientDescriptorBuffer.WriteStorageUIntDescriptor(
                                phys.storageMipDescriptorHandles[mip].index,
                                {nullptr, phys.mipViews[mip], VK_IMAGE_LAYOUT_GENERAL}
                            );
                            break;
                        }
                    }
                }
            }

            phys.descriptorWritten = true;
        }

        if (phys.NeedsAddressRetrieval()) {
            phys.bufferAddress = allocFns.getBufferDeviceAddress(context, phys.buffer);
            phys.addressRetrieved = true;
        }
    }
}

void RenderGraph::PrecomputeBarriers(uint64_t currentFrame)
{
    compiledImageBarriers.Clear();
    compiledBufferBarriers.Clear();
    compiledWaveRanges.Clear();
    crossCutWaitStageMask = 0;
    firstAsyncConsumerWave = UINT32_MAX;

    if (physicalResources.IsEmpty()) { return; }

    constexpr uint8_t ASYNC_READ = 1u;
    constexpr uint8_t ASYNC_WRITE = 2u;
    auto asyncAccess = Core::ArenaArray<uint8_t>(arena, physicalResources.Size());
    for (uint32_t i = 0; i < physicalResources.Size(); i++) { asyncAccess[i] = 0u; }
    constexpr VkAccessFlags2 WRITE_ACCESS = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_WRITE_BIT;

    struct WaveLocalState
    {
        VkPipelineStageFlags2 stages{0};
        VkAccessFlags2 access{0};
        bool wasWritten{false};
        bool bUniformUploadWrite{false};
    };
    auto waveState = Core::ArenaArray<WaveLocalState>(arena, physicalResources.Size());

    auto GetPhysical = [this](uint32_t texIndex) -> PhysicalResource& {
        return physicalResources[textures[texIndex].physicalIndex];
    };

    for (uint32_t waveIdx = 0; waveIdx + 1 < waveOffsets.Size(); waveIdx++) {
        const uint32_t waveStart = waveOffsets[waveIdx];
        const uint32_t waveEnd = waveOffsets[waveIdx + 1];

        // Reset wave-local state
        for (uint32_t i = 0; i < physicalResources.Size(); i++) { waveState[i] = {}; }

        // AutoClears: push pre-clear barriers into the flat array, advance state so wave barrier sees correct oldLayout
        const uint32_t preClearImageStart = static_cast<uint32_t>(compiledImageBarriers.Size());
        for (uint32_t pi = waveStart; pi < waveEnd; pi++) {
            RenderPass* pass = sortedPasses[pi];
            for (const uint32_t texIndex : pass->autoClearTextures) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                compiledImageBarriers.PushBack(VkHelpers::ImageMemoryBarrier(
                    phys.image, VkHelpers::SubresourceRange(phys.aspect),
                    phys.event.stages, phys.event.access, tex.layout,
                    VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                ));
                tex.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                phys.event.stages = VK_PIPELINE_STAGE_2_CLEAR_BIT;
                phys.event.access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            }
        }
        const uint32_t preClearImageCount = static_cast<uint32_t>(compiledImageBarriers.Size()) - preClearImageStart;

        // Record wave barrier range start
        const uint32_t imageStart = static_cast<uint32_t>(compiledImageBarriers.Size());
        const uint32_t bufferStart = static_cast<uint32_t>(compiledBufferBarriers.Size());

        // Read after an async read needs no wait
        auto noteAsyncConsumer = [&](uint32_t physIdx, const VkPipelineStageFlags2 dstStages, const VkAccessFlags2 dstAccess) {
            if (waveIdx < asyncWaveCount) { return; }
            const uint8_t access = asyncAccess[physIdx];
            if ((access & ASYNC_WRITE) == 0u && ((access & ASYNC_READ) == 0u || (dstAccess & WRITE_ACCESS) == 0u)) { return; }
            crossCutWaitStageMask |= dstStages;
            firstAsyncConsumerWave = std::min(firstAsyncConsumerWave, waveIdx);
        };

        auto addImageBarrier = [&](const TextureResource& tex, const PhysicalResource& physRes, VkImageMemoryBarrier2 b) {
            if (physRes.dimensions.bConcurrent) {
                ENGINE_ASSERT(Renderer, b.newLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL && b.newLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, "[RDG] GENERAL-pinned image '{}' used as an attachment", tex.textureId.ToString());
                b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            }
            const bool bAsyncWave = waveIdx < asyncWaveCount;
            const bool bGraphicsAfterCompute = asyncWaveCount > 0 && !bAsyncWave && physRes.bAsyncEvent;
            const bool bComputeAfterGraphics = bAsyncWave && !physRes.bAsyncEvent;
            noteAsyncConsumer(tex.physicalIndex, b.dstStageMask, b.dstAccessMask);
            if (bGraphicsAfterCompute) {
                // Timeline wait is enough, GENERAL->GENERAL so nothing else needed
                ENGINE_ASSERT(Renderer, b.oldLayout == b.newLayout, "[RDG] Image '{}' needs a layout transition across the async cut", tex.textureId.ToString());
                return;
            }

            if (bComputeAfterGraphics) {
                // Case 1: Graphics -> Compute is GENERAL->GENERAL so nothing else needed.
                // Case 2: Compute acquires a new image
                const bool bFreshLife = b.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED;
                if (!bFreshLife) {
                    ENGINE_ASSERT(Renderer, b.oldLayout == b.newLayout, "[RDG] Image '{}' needs a layout transition across the async cut", tex.textureId.ToString());
                    return;
                }
                b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
                b.srcAccessMask = VK_ACCESS_2_NONE;
            }
            for (uint32_t i = imageStart; i < compiledImageBarriers.Size(); i++) {
                auto& e = compiledImageBarriers[i];
                if (e.image == b.image && e.newLayout == b.newLayout) {
                    e.srcStageMask |= b.srcStageMask;
                    e.srcAccessMask |= b.srcAccessMask;
                    e.dstStageMask |= b.dstStageMask;
                    e.dstAccessMask |= b.dstAccessMask;
                    LogImageBarrier(tex.textureId, e, tex.physicalIndex);
                    return;
                }
            }
            compiledImageBarriers.PushBack(b);
            LogImageBarrier(tex.textureId, b, tex.physicalIndex);
        };

        auto addBufferBarrier = [&](const PhysicalResource& physRes, const VkBufferMemoryBarrier2& b) {
            const bool bAsyncWave = waveIdx < asyncWaveCount;
            const bool bGraphicsAfterCompute = asyncWaveCount > 0 && !bAsyncWave && physRes.bAsyncEvent;
            const bool bComputeAfterGraphics = bAsyncWave && !physRes.bAsyncEvent;
            noteAsyncConsumer(static_cast<uint32_t>(&physRes - &physicalResources[0]), b.dstStageMask, b.dstAccessMask);
            if (bGraphicsAfterCompute) {
                // Timeline wait is enough
                return;
            }
            if (bComputeAfterGraphics) {
                // Just acquire (CONCURRENT w/ no layouts, nothing needed)
                return;
            }
            for (uint32_t i = bufferStart; i < compiledBufferBarriers.Size(); i++) {
                auto& e = compiledBufferBarriers[i];
                if (e.buffer == b.buffer) {
                    e.srcStageMask |= b.srcStageMask;
                    e.srcAccessMask |= b.srcAccessMask;
                    e.dstStageMask |= b.dstStageMask;
                    e.dstAccessMask |= b.dstAccessMask;
                    return;
                }
            }
            compiledBufferBarriers.PushBack(b);
        };

        // Collect barriers from all passes in this wave
        for (uint32_t pi = waveStart; pi < waveEnd; pi++) {
            RenderPass* pass = sortedPasses[pi];

            for (const uint32_t texIndex : pass->colorAttachments) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                                                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                                                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
            }

            if (pass->depthStencilAttachment != UINT_MAX) {
                const uint32_t texIndex = pass->depthStencilAttachment;
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                VkPipelineStageFlags2 dstStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                VkAccessFlags2 dstAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
                if ((pass->depthAccessType & DepthAccessType::Write) != DepthAccessType::None) { dstAccess |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; }
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout, dstStages, dstAccess,
                                                                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL));
            }

            for (const uint32_t texIndex : pass->storageImageWrites) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         pass->stages, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL));
            }

            for (const uint32_t texIndex : pass->storageImageReads) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         pass->stages, VK_ACCESS_2_SHADER_STORAGE_READ_BIT, VK_IMAGE_LAYOUT_GENERAL));
            }

            for (const uint32_t texIndex : pass->sampledImageReads) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         pass->stages, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
            }

            for (const uint32_t texIndex : pass->imageReadWrite) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         pass->stages,
                                                                         VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                                                         VK_IMAGE_LAYOUT_GENERAL));
            }

            for (const uint32_t texIndex : pass->blitImageReads) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
            }

            for (const uint32_t texIndex : pass->clearImageWrites) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));
            }

            for (const uint32_t texIndex : pass->blitImageWrites) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));
            }

            for (const uint32_t texIndex : pass->copyImageReads) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
            }

            for (const uint32_t texIndex : pass->copyImageWrites) {
                auto& tex = textures[texIndex];
                auto& phys = GetPhysical(texIndex);
                addImageBarrier(tex, phys, VkHelpers::ImageMemoryBarrier(phys.image, VkHelpers::SubresourceRange(phys.aspect),
                                                                         phys.event.stages, phys.event.access, tex.layout,
                                                                         VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));
            }

            for (const uint32_t bufIndex : pass->bufferWrites) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access, pass->stages, VK_ACCESS_2_SHADER_WRITE_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_SHADER_WRITE_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferReadWrite) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access, pass->stages, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferTransferWrites) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access, pass->stages, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferTransferReads) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access, pass->stages, VK_ACCESS_2_TRANSFER_READ_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_TRANSFER_READ_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferReads) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access, pass->stages, VK_ACCESS_2_SHADER_READ_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_SHADER_READ_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferIndexRead) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_INDEX_READ_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferIndirectReads) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access,
                                     pass->stages | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                                     VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferIndirectCountReads) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access,
                                     VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
            }

            for (const uint32_t bufIndex : pass->bufferTLASWrites) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access,
                                     VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
            }

            for (const uint32_t bufIndex : pass->bufferTLASReads) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access,
                                     pass->stages, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
            }

            for (const uint32_t bufIndex : pass->bufferScratchWrites) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access,
                                     VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
            }

            for (const uint32_t bufIndex : pass->bufferASInputReads) {
                auto& buf = buffers[bufIndex];
                auto& phys = physicalResources[buf.physicalIndex];
                if (phys.bDisableBarriers) { continue; }
                addBufferBarrier(phys, {
                                     VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                     phys.event.stages, phys.event.access,
                                     VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT,
                                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, phys.buffer, 0, VK_WHOLE_SIZE
                                 });
                LogBufferBarrier(buf.bufferId, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
            }
        }

        compiledWaveRanges.PushBack({
            preClearImageStart, preClearImageCount,
            imageStart, static_cast<uint32_t>(compiledImageBarriers.Size()) - imageStart,
            bufferStart, static_cast<uint32_t>(compiledBufferBarriers.Size()) - bufferStart
        });

        // Update phys.event and tex.layout for all accesses in this wave.
        // Writes stamp directly; reads OR into the physical event only if no write claimed it.
        for (uint32_t pi = waveStart; pi < waveEnd; pi++) {
            RenderPass* pass = sortedPasses[pi];

            auto stampWrite = [&](uint32_t physIdx, VkPipelineStageFlags2 stage, VkAccessFlags2 access) {
                waveState[physIdx] = {stage, access, true};
            };
            auto stampRead = [&](uint32_t physIdx, VkPipelineStageFlags2 stage, VkAccessFlags2 access) {
                if (!waveState[physIdx].wasWritten) {
                    waveState[physIdx].stages |= stage;
                    waveState[physIdx].access |= access;
                }
            };
            auto setLayout = [&](uint32_t texIdx, VkImageLayout layout) {
                textures[texIdx].layout = physicalResources[textures[texIdx].physicalIndex].dimensions.bConcurrent ? VK_IMAGE_LAYOUT_GENERAL : layout;
            };

            for (const uint32_t i : pass->colorAttachments) {
                textures[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                stampWrite(textures[i].physicalIndex, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            }

            if (pass->depthStencilAttachment != UINT_MAX) {
                const uint32_t i = pass->depthStencilAttachment;
                textures[i].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                VkAccessFlags2 acc = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
                if ((pass->depthAccessType & DepthAccessType::Write) != DepthAccessType::None) { acc |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; }
                const bool isWrite = (pass->depthAccessType & DepthAccessType::Write) != DepthAccessType::None;
                const VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                if (isWrite) { stampWrite(textures[i].physicalIndex, stage, acc); }
                else { stampRead(textures[i].physicalIndex, stage, acc); }
            }

            for (const uint32_t i : pass->storageImageWrites) {
                setLayout(i, VK_IMAGE_LAYOUT_GENERAL);
                stampWrite(textures[i].physicalIndex, pass->stages, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            }
            for (const uint32_t i : pass->imageReadWrite) {
                setLayout(i, VK_IMAGE_LAYOUT_GENERAL);
                stampWrite(textures[i].physicalIndex, pass->stages, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            }
            for (const uint32_t i : pass->clearImageWrites) {
                setLayout(i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                stampWrite(textures[i].physicalIndex, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            }
            for (const uint32_t i : pass->blitImageWrites) {
                setLayout(i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                stampWrite(textures[i].physicalIndex, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            }
            for (const uint32_t i : pass->copyImageWrites) {
                setLayout(i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                stampWrite(textures[i].physicalIndex, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            }

            for (const uint32_t i : pass->storageImageReads) {
                setLayout(i, VK_IMAGE_LAYOUT_GENERAL);
                stampRead(textures[i].physicalIndex, pass->stages, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
            }
            for (const uint32_t i : pass->sampledImageReads) {
                setLayout(i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                stampRead(textures[i].physicalIndex, pass->stages, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            }
            for (const uint32_t i : pass->blitImageReads) {
                setLayout(i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                stampRead(textures[i].physicalIndex, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            }
            for (const uint32_t i : pass->copyImageReads) {
                setLayout(i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                stampRead(textures[i].physicalIndex, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            }

            for (const uint32_t b : pass->bufferWrites) { waveState[buffers[b].physicalIndex] = {pass->stages, VK_ACCESS_2_SHADER_WRITE_BIT, true, pass->bUniformUpload}; }
            for (const uint32_t b : pass->bufferReadWrite) { waveState[buffers[b].physicalIndex] = {pass->stages, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, true}; }
            for (const uint32_t b : pass->bufferTransferWrites) { waveState[buffers[b].physicalIndex] = {pass->stages, VK_ACCESS_2_TRANSFER_WRITE_BIT, true, pass->bUniformUpload}; }
            for (const uint32_t b : pass->bufferReads) { stampRead(buffers[b].physicalIndex, pass->stages, VK_ACCESS_2_SHADER_READ_BIT); }
            for (const uint32_t b : pass->bufferTransferReads) { stampRead(buffers[b].physicalIndex, pass->stages, VK_ACCESS_2_TRANSFER_READ_BIT); }
            for (const uint32_t b : pass->bufferIndexRead) { stampRead(buffers[b].physicalIndex, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT); }
            for (const uint32_t b : pass->bufferIndirectReads) { stampRead(buffers[b].physicalIndex, pass->stages | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT); }
            for (const uint32_t b : pass->bufferIndirectCountReads) { stampRead(buffers[b].physicalIndex, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT); }
            for (const uint32_t b : pass->bufferTLASWrites) { waveState[buffers[b].physicalIndex] = {VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, true}; }
            for (const uint32_t b : pass->bufferScratchWrites) { waveState[buffers[b].physicalIndex] = {VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, true}; }
            for (const uint32_t b : pass->bufferTLASReads) { stampRead(buffers[b].physicalIndex, pass->stages, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR); }
            for (const uint32_t b : pass->bufferASInputReads) { stampRead(buffers[b].physicalIndex, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT); }
        }

        // Flush wave-local state into phys.event
        for (uint32_t physIdx = 0; physIdx < physicalResources.Size(); physIdx++) {
            const auto& s = waveState[physIdx];
            if (s.stages != 0) {
                physicalResources[physIdx].event.stages = s.stages;
                physicalResources[physIdx].event.access = s.access;
                physicalResources[physIdx].bAsyncEvent = waveIdx < asyncWaveCount;
                if (waveIdx < asyncWaveCount && !s.bUniformUploadWrite) { asyncAccess[physIdx] |= s.wasWritten ? ASYNC_READ | ASYNC_WRITE : ASYNC_READ; }
                if (waveIdx >= asyncWaveCount) {
                    physicalResources[physIdx].lastGraphicsFrame = currentFrame;
                    if (s.wasWritten) {
                        physicalResources[physIdx].lastGraphicsWriteFrame = currentFrame;
                    }
                }
            }
        }
    }
}

void RenderGraph::Compile(uint64_t currentFrame)
{
    AllocateHostBufferStaging();

    ExpandResourceReferences();

    AccumulateUsage();

    BuildDependencyEdges();

    PropagateAsyncPasses();

    TopologicalSortPasses();

    CalculateLifetimes();

    PopulateAutoClearTextures();

    AssignPhysicalResources(currentFrame);

    ValidateAsyncHazards(currentFrame);

    PrecomputeBarriers(currentFrame);

#ifdef WDEBUG
    if constexpr (RDG_TRACE_ALIASING) { RecordTraceFrame(currentFrame); }
#endif
}

#ifdef WDEBUG
void RenderGraph::RecordTraceFrame(uint64_t currentFrame)
{
    traceHead = (traceHead + 1) % RDG_TRACE_FRAMES;
    TraceFrame& trace = traceHistory[traceHead];
    trace.frame = currentFrame;
    trace.markerFrame = 0;
    trace.asyncWaveCount = asyncWaveCount;
    trace.crossCutWaitStageMask = crossCutWaitStageMask;
    trace.passCount = 0;
    for (const RenderPass* pass : sortedPasses) {
        if (trace.passCount >= RDG_MAX_PASSES) { break; }
        trace.passes[trace.passCount++] = {pass->renderPassId, static_cast<uint16_t>(pass->waveIndex), pass->waveIndex < asyncWaveCount};
    }
    trace.resourceCount = 0;
    auto add = [&](StringID name, uint32_t physicalIndex, uint32_t firstPass, uint32_t lastPass, bool bAsyncTouched, bool bImage) {
        if (physicalIndex == UINT32_MAX || firstPass == UINT32_MAX || trace.resourceCount >= RDG_TRACE_MAX_RESOURCES) { return; }
        const PhysicalResource& phys = physicalResources[physicalIndex];
        const RenderPass* first = sortedPasses[firstPass];
        const RenderPass* last = sortedPasses[lastPass];
        trace.resources[trace.resourceCount++] = {
            .name = name,
            .firstPass = first->renderPassId,
            .lastPass = last->renderPassId,
            .handle = bImage ? reinterpret_cast<uint64_t>(phys.image) : reinterpret_cast<uint64_t>(phys.buffer),
            .address = bImage ? 0 : phys.bufferAddress,
            .lastGraphicsFrame = phys.lastGraphicsFrame,
            .physicalIndex = physicalIndex,
            .firstWave = static_cast<uint16_t>(first->waveIndex),
            .lastWave = static_cast<uint16_t>(last->waveIndex),
            .bAsync = bAsyncTouched,
            .bImage = bImage,
        };
    };
    for (const TextureResource& tex : textures) { add(tex.textureId, tex.physicalIndex, tex.firstPass, tex.lastPass, tex.bAsyncTouched, true); }
    for (const BufferResource& buf : buffers) { add(buf.bufferId, buf.physicalIndex, buf.firstPass, buf.lastPass, buf.bAsyncTouched, false); }
}

void RenderGraph::DumpTraceHistory() const
{
    if constexpr (!RDG_TRACE_ALIASING) { return; }
    LOG_ERROR(Renderer, "[RDG trace] last {} compiled frames, oldest first", RDG_TRACE_FRAMES);
    for (uint32_t age = RDG_TRACE_FRAMES; age-- > 0;) {
        const TraceFrame& trace = traceHistory[(traceHead + RDG_TRACE_FRAMES - age) % RDG_TRACE_FRAMES];
        if (trace.frame == RDG_FRAME_NEVER) { continue; }
        LOG_ERROR(Renderer, "[RDG trace] frame {} (gpu marker frame {}): {} passes, async waves [0, {}), cross-cut wait stages 0x{:x}, {} resources",
                  trace.frame, trace.markerFrame, trace.passCount, trace.asyncWaveCount, trace.crossCutWaitStageMask, trace.resourceCount);
        for (uint32_t i = 0; i < trace.passCount; ++i) {
            const TracePass& pass = trace.passes[i];
            LOG_ERROR(Renderer, "[RDG trace]   pass w{} {} '{}'", pass.wave, pass.bAsync ? "async" : "gfx", pass.name.ToString());
        }
        for (uint32_t i = 0; i < trace.resourceCount; ++i) {
            const TraceResource& head = trace.resources[i];
            bool bSeen = false;
            for (uint32_t j = 0; j < i && !bSeen; ++j) { bSeen = trace.resources[j].bImage == head.bImage && trace.resources[j].physicalIndex == head.physicalIndex; }
            if (bSeen) { continue; }
            LOG_ERROR(Renderer, "[RDG trace]   {} phys {} 0x{:x} address 0x{:x} last graphics frame {}", head.bImage ? "image" : "buffer", head.physicalIndex, head.handle, head.address,
                      head.lastGraphicsFrame == RDG_FRAME_NEVER ? -1 : static_cast<int64_t>(head.lastGraphicsFrame));
            for (uint32_t j = i; j < trace.resourceCount; ++j) {
                const TraceResource& r = trace.resources[j];
                if (r.bImage != head.bImage || r.physicalIndex != head.physicalIndex) { continue; }
                LOG_ERROR(Renderer, "[RDG trace]     '{}' {} w{}-{} '{}'..'{}'", r.name.ToString(), r.bAsync ? "async-touched" : "gfx", r.firstWave, r.lastWave, r.firstPass.ToString(), r.lastPass.ToString());
            }
        }
    }
}
#endif

void RenderGraph::Execute(VkCommandBuffer uniformUploadCmd, VkCommandBuffer asyncCmd, VkCommandBuffer preCutCmd, VkCommandBuffer cmd)
{
    ZoneScoped;

    bFrameCorrupted = false;

    if (bDebugLogging) {
        LOG_INFO(Renderer, "=== RenderGraph Execution ===");
        LOG_INFO(Renderer, "[RDG] First graphics wave depending on the async cut: {}, uniform uploads: {}", firstAsyncConsumerWave, bHasUniformUploads);
    }

    gpuTimestampQuery.BeginFrame(preCutCmd, currentFrameIndex);
#ifdef WDEBUG
    BeginGpuMarkerFrame();
    if constexpr (RDG_TRACE_ALIASING) { traceHistory[traceHead].markerFrame = CurrentGpuMarkerFrame(); }
#endif

    auto GetPhysical = [this](uint32_t texIndex) -> PhysicalResource& {
        return physicalResources[textures[texIndex].physicalIndex];
    };

    for (uint32_t waveIdx = 0; waveIdx < compiledWaveRanges.Size(); waveIdx++) {
        ZoneScopedN("Wave");
        const uint32_t waveStart = waveOffsets[waveIdx];
        const uint32_t waveEnd = waveOffsets[waveIdx + 1];
        const WaveBarrierRange& range = compiledWaveRanges[waveIdx];
        const bool bAsyncWave = waveIdx < asyncWaveCount;
        VkCommandBuffer waveCmd = bAsyncWave ? asyncCmd : waveIdx < firstAsyncConsumerWave ? preCutCmd : cmd;

        if (bDebugLogging) {
            LOG_INFO(Renderer, "[WAVE {}]{} passes {}-{}", waveIdx, bAsyncWave ? " (async)" : "", waveStart, waveEnd - 1);
        }

        // AutoClears: one barrier batch for the whole wave, then issue clear commands
        if (range.preClearImageCount > 0) {
            ZoneScopedN("AutoClear");
            VkDependencyInfo depInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            depInfo.imageMemoryBarrierCount = range.preClearImageCount;
            depInfo.pImageMemoryBarriers = compiledImageBarriers.Data() + range.preClearImageStart;
            allocFns.cmdPipelineBarrier2(waveCmd, &depInfo);

            for (uint32_t pi = waveStart; pi < waveEnd; pi++) {
                RenderPass* pass = sortedPasses[pi];
                for (const uint32_t texIndex : pass->autoClearTextures) {
                    auto& tex = textures[texIndex];
                    auto& phys = GetPhysical(texIndex);
                    VkImageSubresourceRange subRange = VkHelpers::SubresourceRange(phys.aspect);
                    if (phys.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) {
                        allocFns.cmdClearDepthStencilImage(waveCmd, phys.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &tex.clear.value().depthStencil, 1, &subRange);
                    }
                    else {
                        allocFns.cmdClearColorImage(waveCmd, phys.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &tex.clear.value().color, 1, &subRange);
                    }
                }
            }
        }

        // Submit the precomputed wave barrier
        if (range.imageCount > 0 || range.bufferCount > 0) {
            ZoneScopedN("PipelineBarrier");
            if (bDebugLogging) {
                LOG_INFO(Renderer, "  Wave {} barrier: {} image, {} buffer", waveIdx, range.imageCount, range.bufferCount);
            }
            VkDependencyInfo depInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            depInfo.imageMemoryBarrierCount = range.imageCount;
            depInfo.pImageMemoryBarriers = compiledImageBarriers.Data() + range.imageStart;
            depInfo.bufferMemoryBarrierCount = range.bufferCount;
            depInfo.pBufferMemoryBarriers = compiledBufferBarriers.Data() + range.bufferStart;
            allocFns.cmdPipelineBarrier2(waveCmd, &depInfo);
        }

        // Execute all passes in this wave
        for (uint32_t pi = waveStart; pi < waveEnd; pi++) {
            RenderPass* pass = sortedPasses[pi];
            if (bDebugLogging) {
                LOG_INFO(Renderer, "  [PASS] {}{}", pass->renderPassId.ToString(), pass->bUniformUpload ? " (uniform upload)" : "");
            }
            if (pass->executeInvoke) {
                ZoneScopedN("Execute");
                ZoneText(pass->renderPassId.ToString(), strlen(pass->renderPassId.ToString()));
                VkCommandBuffer passCmd = pass->bUniformUpload ? uniformUploadCmd : waveCmd;
#ifdef WDEBUG
                VkDebugUtilsLabelEXT label = {};
                label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
                label.pLabelName = pass->renderPassId.ToString();
                allocFns.cmdBeginDebugUtilsLabel(passCmd, &label);
                WriteGpuPassMarker(passCmd, bAsyncWave, false, pi, pass->renderPassId.ToString());
#endif
                if (!bAsyncWave) {
                    gpuTimestampQuery.BeginPass(passCmd, currentFrameIndex, pass->category);
                }
                currentRecordingPass = pass;
                pass->executeInvoke(pass->executeObj, passCmd, context, *this);
                currentRecordingPass = nullptr;
                if (!bAsyncWave) {
                    gpuTimestampQuery.EndPass(passCmd, currentFrameIndex);
                }
#ifdef WDEBUG
                WriteGpuPassMarker(passCmd, bAsyncWave, true, pi, pass->renderPassId.ToString());
                allocFns.cmdEndDebugUtilsLabel(passCmd);
#endif
            }
        }
    }

    if (bDebugLogging) {
        LOG_INFO(Renderer, "[GPU PROFILE] Total {:.3f} ms", lastGpuProfile.totalMs);
        for (uint32_t bit = 0; bit < RENDER_CATEGORY_BIT_COUNT; ++bit) {
            if (lastGpuProfile.leafMs[bit] > 0.0f) {
                LOG_INFO(Renderer, "  {}: {:.3f} ms", RENDER_CATEGORY_NAMES[bit], lastGpuProfile.leafMs[bit]);
            }
        }
    }

    //
    {
        ZoneScopedN("FinalBarriers");
        if (bDebugLogging) {
            LOG_INFO(Renderer, "[FINAL BARRIERS]");
        }
        Core::InlineVector<VkImageMemoryBarrier2, 16> finalBarriers;
        for (auto& tex : textures) {
            if (tex.HasPhysical() && tex.HasFinalLayout()) {
                auto& phys = physicalResources[tex.physicalIndex];
                if (tex.layout != tex.finalLayout) {
                    auto finalBarrier = VkHelpers::ImageMemoryBarrier(
                        phys.image, VkHelpers::SubresourceRange(phys.aspect),
                        phys.event.stages, phys.event.access, tex.layout,
                        VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_ACCESS_2_NONE, tex.finalLayout
                    );
                    LogImageBarrier(tex.textureId, finalBarrier, tex.physicalIndex);
                    finalBarriers.PushBack(finalBarrier);
                    tex.layout = tex.finalLayout;
                }
            }
        }
        if (!finalBarriers.IsEmpty()) {
            VkDependencyInfo depInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            depInfo.imageMemoryBarrierCount = static_cast<uint32_t>(finalBarriers.Size());
            depInfo.pImageMemoryBarriers = finalBarriers.Data();
            allocFns.cmdPipelineBarrier2(cmd, &depInfo);
        }
    }
}

void RenderGraph::PrepareSwapchain(VkCommandBuffer cmd, RDGTexture texture)
{
    if (!texture.IsValid()) {
        LOG_ERROR(Renderer, "[RenderGraph::PrepareSwapchain] Prepare swapchain failed.");
        return;
    }

    TextureResource& swapchainTexture = ResolveTexture(texture);
    auto& phys = physicalResources[swapchainTexture.physicalIndex];

    VkImageMemoryBarrier2 presentBarrier = VkHelpers::ImageMemoryBarrier(
        phys.image,
        VkHelpers::SubresourceRange(VK_IMAGE_ASPECT_COLOR_BIT),
        phys.event.stages, phys.event.access, swapchainTexture.layout,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
    );

    VkDependencyInfo depInfo = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    depInfo.imageMemoryBarrierCount = 1;
    depInfo.pImageMemoryBarriers = &presentBarrier;
    allocFns.cmdPipelineBarrier2(cmd, &depInfo);
}

void RenderGraph::FrameStartReset(uint32_t _currentFrameIndex, uint64_t currentFrame, uint64_t maxFramesUnused)
{
    ZoneScoped;

    currentFrameIndex = _currentFrameIndex;
    //
    {
        TransientUploadArena& arena = uploadArenas[currentFrameIndex];
        arena.peakUsed = std::max(arena.peakUsed, arena.allocator.GetUsed());
        arena.allocator.Reset();
        if (++arena.usesSinceShrinkCheck >= RDG_UPLOAD_ARENA_SHRINK_USES) {
            const size_t target = std::max(static_cast<size_t>(RDG_DEFAULT_UPLOAD_LINEAR_ALLOCATOR_SIZE), NextPowerOfTwo(arena.peakUsed * 2));
            if (arena.peakUsed * 4 <= arena.size && target < arena.size) { RecreateTransientArena(currentFrameIndex, target); }
            arena.peakUsed = 0;
            arena.usesSinceShrinkCheck = 0;
        }
    }

    for (int32_t i = static_cast<int32_t>(retiredBuffers.Size()) - 1; i >= 0; --i) {
        RetiredBuffer& retired = retiredBuffers[i];
        if (--retired.framesRemaining > 0) { continue; }
        allocFns.destroyBuffer(context, retired.buffer, retired.allocation);
        retiredBuffers.SwapRemove(i);
    }

    //
    {
        ZoneScopedN("CaptureRingVersions");
        CaptureRingVersions();
        for (auto& entry : hostBuffers) {
            if (entry.bShared) { continue; }
            HostBuffer& slot = entry.slots[currentFrameIndex];
            if (slot.buffer == VK_NULL_HANDLE) { continue; }
            if (const BufferResource* buf = GetBuffer(entry.name)) {
                slot.lastState = GetBufferState(RDGBuffer{buf->index});
            }
        }
    }

    //
    {
        ZoneScopedN("ClearContainers");
        for (RenderPass* pass : passes) {
            pass->~RenderPass();
        }
        passes.Clear();
        textures.Clear();
        textureNameToIndex.Clear();
        buffers.Clear();
        bufferNameToIndex.Clear();
        arena->Reset();
        passes = Core::ArenaFixedVector<RenderPass*>(arena, RDG_MAX_PASSES);
        sortedPasses = Core::ArenaFixedVector<RenderPass*>(arena, RDG_MAX_PASSES);
        asyncPassCount = 0;
        asyncWaveCount = 0;
        textures = Core::ArenaFixedVector<TextureResource>(arena, RDG_MAX_TEXTURES);
        textureNameToIndex = Core::ArenaFixedMap<StringID, uint32_t>(arena, RDG_MAX_TEXTURES);
        buffers = Core::ArenaFixedVector<BufferResource>(arena, RDG_MAX_BUFFERS);
        bufferNameToIndex = Core::ArenaFixedMap<StringID, uint32_t>(arena, RDG_MAX_BUFFERS);

        for (auto& phys : physicalResources) {
            phys.logicalResourceIndices.Clear();
            phys.bCanAlias = true;
            if (!bDebugLogging) { phys.usageChain.Clear(); }
        }

        if (bDebugLogging) {
            debugCaptureFramesLeft--;
            if (debugCaptureFramesLeft == 0) {
                LOG_INFO(Renderer, "=== Physical Resource Aliasing Chains (2-frame) ===");
                for (uint32_t i = 0; i < physicalResources.Size(); i++) {
                    auto& phys = physicalResources[i];
                    if (!phys.usageChain.IsEmpty()) {
                        LOG_INFO(Renderer, "  Phys[{}]: {}", i, phys.usageChain.c_str());
                    }
                    phys.usageChain.Clear();
                }
                bDebugLogging = false;
            }
        }
    }

    //
    {
        ZoneScopedN("CleanupUnusedPhysicalResources");
        for (int i = static_cast<int>(physicalResources.Size()) - 1; i >= 0; --i) {
            auto& phys = physicalResources[i];

            if (bRemoveSwapchainPhysicals && phys.bIsSwapchain) {
                physicalResources.RemoveAt(i);
                OnPhysicalRemoved(static_cast<uint32_t>(i));
                continue;
            }

            if (phys.bIsImported) { continue; }
            if (!phys.IsAllocated()) { continue; }

            if (bDestroyViewportAssociated && phys.bIsViewportScaled) {
                DestroyPhysicalResource(phys);
                physicalResources.RemoveAt(i);
                OnPhysicalRemoved(static_cast<uint32_t>(i));
            }
            else if (currentFrame - phys.lastUsedFrame > maxFramesUnused) {
                DestroyPhysicalResource(phys);
                physicalResources.RemoveAt(i);
                OnPhysicalRemoved(static_cast<uint32_t>(i));
            }
        }
    }

    bDestroyViewportAssociated = false;
    bRemoveSwapchainPhysicals = false;
    bDropAllRings = false;
    bDropViewportRings = false;
}

void RenderGraph::ClearReadbacks() const
{
    for (const TransientReadback& readback : meshletCountReadbacks) {
        std::memset(readback.mappedData, 0, sizeof(ReadbackStruct));
    }
}

void RenderGraph::OnPhysicalRemoved(uint32_t physicalIndex)
{
    for (ResourceRing& ring : rings) {
        for (ResourceRingVersion& version : ring.versions) {
            if (version.physicalIndex == physicalIndex) {
                LOG_ERROR(Renderer, "[RDG] Versioned '{}' lost a physical to garbage collection", ring.name.ToString());
                version = {};
            }
            else if (version.IsValid() && version.physicalIndex > physicalIndex) {
                version.physicalIndex--;
            }
        }
    }
}

ResourceRing* RenderGraph::FindRing(StringID name)
{
    for (ResourceRing& ring : rings) {
        if (ring.name == name) { return &ring; }
    }
    return nullptr;
}

static StringID RingVersionName(StringID name, uint32_t age)
{
    if (age == 0) { return name; }
#ifdef WDEBUG
    const Core::InlineString<128> str = Core::InlineString<128>::Format("%s@%u", name.ToString(), age);
    return StringID(str.c_str(), str.Size());
#else
    return StringID(name.id ^ (0x9E3779B97F4A7C15ull * (static_cast<uint64_t>(age) + 1ull)));
#endif
}

void RenderGraph::ResetRing(ResourceRing& ring)
{
    for (uint32_t d = 0; d <= ring.depth; ++d) {
        ResourceRingVersion& version = ring.versions[d];
        if (!version.IsValid()) { continue; }
        if (ring.bImage) {
            if (TextureResource* tex = GetTexture(ring.versionNames[d])) {
                if (tex->physicalIndex == version.physicalIndex) {
                    DetachTexture(*tex);
                }
            }
        }
        else if (BufferResource* buf = GetBuffer(ring.versionNames[d])) {
            if (buf->physicalIndex == version.physicalIndex) {
                DetachBuffer(*buf);
            }
        }
        version = {};
    }
}

void RenderGraph::BindRingLogicals(ResourceRing& ring)
{
    auto attach = [&](uint32_t physicalIndex, uint32_t logicalIndex, StringID id) {
        PhysicalResource& phys = physicalResources[physicalIndex];
        phys.logicalResourceIndices.PushBack(logicalIndex);
        phys.bCanAlias = false;
        phys.usageChain.Clear();
        AppendUsageChain(phys, id, false, bDebugLogging);
    };
    auto bindTexture = [&](StringID id, const ResourceRingVersion& version) {
        TextureResource* tex = GetOrCreateTexture(id);
        tex->textureInfo = ring.texInfo;
        tex->bCanUseAliasedTexture = false;
        tex->bIsViewportScaled = ring.bViewportScaled;
        tex->bAsyncTouched |= ring.bConcurrent;
        tex->bDeclaredThisFrame = true;
        tex->accumulatedUsage |= ring.extraUsage;
        if (version.IsValid()) {
            tex->layout = version.layout;
            tex->physicalIndex = version.physicalIndex;
            attach(version.physicalIndex, tex->index, id);
        }
    };
    auto bindBuffer = [&](StringID id, const ResourceRingVersion& version) {
        BufferResource* buf = GetOrCreateBuffer(id);
        buf->bufferInfo.size = ring.bufferSize;
        buf->minAlignment = ring.minAlignment;
        buf->bIsAccelerationStructure = ring.bTLAS;
        buf->category |= ring.category;
        buf->bCanUseAliasedBuffer = false;
        buf->bDeclaredThisFrame = true;
        buf->accumulatedUsage |= ring.extraUsage;
        if (version.IsValid()) {
            buf->physicalIndex = version.physicalIndex;
            attach(version.physicalIndex, buf->index, id);
        }
    };
    auto bind = [&](StringID id, const ResourceRingVersion& version) {
        if (ring.bImage) { bindTexture(id, version); }
        else { bindBuffer(id, version); }
    };

    const bool bShift = ring.source == VersionSource::Fresh || ring.source == VersionSource::Emplaced;
    if (bShift) {
        for (uint32_t d = ring.depth; d >= 1; --d) { ring.versions[d] = ring.versions[d - 1]; }
        ring.versions[0] = {};
    }
    for (uint32_t d = 1; d <= ring.depth; ++d) {
        if (ring.versions[d].IsValid()) { bind(ring.versionNames[d], ring.versions[d]); }
    }

    switch (ring.source) {
        case VersionSource::Fresh:
            bind(ring.name, ring.versions[0]);
            if (ring.bImage) { GetTexture(ring.name)->clear = ring.clear; }
            break;
        case VersionSource::Emplaced:
            break;
        case VersionSource::NoShiftReadOnly:
            if (ring.versions[0].IsValid()) { bind(ring.name, ring.versions[0]); }
            break;
        case VersionSource::NoShiftReadWrite:
            ENGINE_ASSERT(Renderer, ring.versions[0].IsValid(), "Versioned '{}' declared NoShiftReadWrite with nothing produced yet; declare it Fresh first (HasVersion(name, 0))", ring.name.ToString());
            bind(ring.name, ring.versions[0]);
            break;
    }
}

void RenderGraph::      CaptureRingVersions()
{
    auto bOnViewportPhysical = [&](const ResourceRing& ring) {
        if (ring.bViewportScaled) { return true; }
        for (uint32_t d = 0; d <= ring.depth; ++d) {
            if (ring.versions[d].IsValid() && physicalResources[ring.versions[d].physicalIndex].bIsViewportScaled) { return true; }
        }
        return false;
    };

    for (int32_t r = static_cast<int32_t>(rings.Size()) - 1; r >= 0; --r) {
        ResourceRing& ring = rings[r];
        if (bDropAllRings || !ring.bDeclaredThisFrame || (bDestroyViewportAssociated && ring.bViewportScaled) || (bDropViewportRings && bOnViewportPhysical(ring))) {
            rings.SwapRemove(r);
            continue;
        }

        // Keep what this frame's passes left each version in
        if (ring.bImage) {
            for (uint32_t d = 0; d <= ring.depth; ++d) {
                ResourceRingVersion& version = ring.versions[d];
                if (!version.IsValid()) { continue; }
                if (const TextureResource* tex = GetTexture(ring.versionNames[d])) {
                    if (tex->physicalIndex == version.physicalIndex) {
                        version.layout = tex->layout;
                    }
                }
            }
        }

        // Slot 0 is pending after a shift
        if (ring.source == VersionSource::Fresh || ring.source == VersionSource::Emplaced) {
            const StringID sourceName = ring.emplaceSource.IsValid() ? ring.emplaceSource : ring.name;
            ResourceRingVersion produced{};
            if (ring.bImage) {
                if (const TextureResource* tex = GetTexture(sourceName)) {
                    if (tex->HasPhysical()) {
                        produced = {tex->physicalIndex, tex->layout};
                        ring.texInfo = tex->textureInfo;
                    }
                }
            }
            else if (const BufferResource* buf = GetBuffer(sourceName)) {
                if (buf->HasPhysical()) {
                    produced = {buf->physicalIndex};
                    ring.bufferSize = buf->bufferInfo.size;
                    ring.minAlignment = buf->minAlignment;
                }
            }
            if (produced.IsValid()) { ring.versions[0] = produced; }
            else { LOG_ERROR(Renderer, "[RDG] Versioned '{}' has no physical to keep this frame; history kept", ring.name.ToString()); }
        }

        ring.bDeclaredThisFrame = false;
        ring.source = VersionSource::NoShiftReadOnly;
        ring.emplaceSource = {};
    }
}

template<typename T>
RDGRing<T> RenderGraph::MakeRingHandle(const ResourceRing& ring)
{
    RDGRing<T> handle{};
    handle.ringIndex = static_cast<uint32_t>(&ring - rings.Data());
    for (uint32_t d = 0; d <= ring.depth; ++d) {
        if constexpr (std::is_same_v<T, RDGTexture>) { handle.versions[d] = FindTexture(ring.versionNames[d]); }
        else { handle.versions[d] = FindBuffer(ring.versionNames[d]); }
    }
    return handle;
}

RDGTextureRing RenderGraph::CreateVersionedTexture(StringID name, const TextureInfo& texInfo, uint32_t depth, VersionSource source, bool bIsViewportScaled, VkImageUsageFlags extraUsage, bool bConcurrent, std::optional<VkClearValue> clearValue)
{
    ENGINE_ASSERT(Renderer, depth <= RDG_MAX_RING_DEPTH, "Versioned texture '{}' depth {} exceeds RDG_MAX_RING_DEPTH", name.ToString(), depth);
    ENGINE_ASSERT(Renderer, texInfo.format != VK_FORMAT_UNDEFINED, "Texture info uses undefined format");
    ENGINE_ASSERT(Renderer, textureNameToIndex.Find(name) == nullptr, "Versioned texture '{}' collides with a texture already declared this frame", name.ToString());

    ResourceRing* ring = FindRing(name);
    if (ring == nullptr) {
        rings.PushBack(ResourceRing{});
        ring = &rings.Back();
        ring->name = name;
        ring->bImage = true;
    }
    else {
        ENGINE_ASSERT(Renderer, ring->bImage, "Versioned texture '{}' was declared as a buffer ring", name.ToString());
        const bool bSame = ring->depth == depth && ring->bViewportScaled == bIsViewportScaled && ring->bConcurrent == bConcurrent && ring->texInfo.format == texInfo.format && ring->texInfo.width == texInfo.width
                           && ring->texInfo.height == texInfo.height && ring->texInfo.mipLevels == texInfo.mipLevels && ring->texInfo.depth == texInfo.depth;
        if (!bSame) {
            LOG_WARN(Renderer, "[RDG] Versioned texture '{}' redeclared with a new description; history dropped", name.ToString());
            ResetRing(*ring);
        }
    }
    ring->depth = depth;
    ring->texInfo = texInfo;
    ring->clear = clearValue;
    ring->bViewportScaled = bIsViewportScaled;
    ring->bConcurrent = bConcurrent;
    ring->extraUsage = extraUsage;
    for (uint32_t d = 0; d <= depth; ++d) { ring->versionNames[d] = RingVersionName(name, d); }
    ring->bDeclaredThisFrame = true;
    ring->source = source;
    ring->emplaceSource = {};
    BindRingLogicals(*ring);
    return MakeRingHandle<RDGTexture>(*ring);
}

RDGBufferRing RenderGraph::CreateVersionedBuffer(StringID name, VkDeviceSize size, uint32_t depth, VersionSource source, VkDeviceSize minAlignment, VkBufferUsageFlags extraUsage)
{
    ENGINE_ASSERT(Renderer, depth <= RDG_MAX_RING_DEPTH, "Versioned buffer '{}' depth {} exceeds RDG_MAX_RING_DEPTH", name.ToString(), depth);
    ENGINE_ASSERT(Renderer, size > 0, "Versioned buffer '{}' requested with zero size", name.ToString());
    ENGINE_ASSERT(Renderer, bufferNameToIndex.Find(name) == nullptr, "Versioned buffer '{}' collides with a buffer already declared this frame", name.ToString());

    ResourceRing* ring = FindRing(name);
    if (ring == nullptr) {
        rings.PushBack(ResourceRing{});
        ring = &rings.Back();
        ring->name = name;
    }
    else {
        ENGINE_ASSERT(Renderer, !ring->bImage && !ring->bTLAS, "Versioned buffer '{}' was declared as a texture or TLAS ring", name.ToString());
        if (ring->depth != depth || ring->bufferSize != size || ring->minAlignment != minAlignment) {
            LOG_WARN(Renderer, "[RDG] Versioned buffer '{}' redeclared with a new description; history dropped", name.ToString());
            ResetRing(*ring);
        }
    }
    ring->depth = depth;
    ring->bufferSize = size;
    ring->minAlignment = minAlignment;
    ring->extraUsage = extraUsage;
    for (uint32_t d = 0; d <= depth; ++d) { ring->versionNames[d] = RingVersionName(name, d); }
    ring->bDeclaredThisFrame = true;
    ring->source = source;
    ring->emplaceSource = {};
    BindRingLogicals(*ring);
    return MakeRingHandle<RDGBuffer>(*ring);
}

RDGBufferRing RenderGraph::CreateVersionedTLAS(StringID name, VkDeviceSize asSize, RenderCategory category)
{
    ENGINE_ASSERT(Renderer, bufferNameToIndex.Find(name) == nullptr, "Versioned TLAS '{}' collides with a buffer already declared this frame", name.ToString());

    ResourceRing* ring = FindRing(name);
    if (ring == nullptr) {
        rings.PushBack(ResourceRing{});
        ring = &rings.Back();
        ring->name = name;
        ring->bTLAS = true;
    }
    else {
        ENGINE_ASSERT(Renderer, ring->bTLAS, "Versioned TLAS '{}' was declared as a different ring kind", name.ToString());
        if (ring->bufferSize != asSize) {
            LOG_WARN(Renderer, "[RDG] Versioned TLAS '{}' resized; history dropped", name.ToString());
            ResetRing(*ring);
        }
    }
    ring->depth = 1;
    ring->bufferSize = asSize;
    ring->category = category;
    for (uint32_t d = 0; d <= 1; ++d) { ring->versionNames[d] = RingVersionName(name, d); }
    ring->bDeclaredThisFrame = true;
    ring->source = VersionSource::Fresh;
    ring->emplaceSource = {};
    BindRingLogicals(*ring);
    return MakeRingHandle<RDGBuffer>(*ring);
}

void RenderGraph::EmplaceVersion(StringID resourceDst, StringID resourceSrc)
{
    ResourceRing* ring = FindRing(resourceDst);
    ENGINE_ASSERT(Renderer, ring != nullptr && ring->bDeclaredThisFrame, "EmplaceVersion: '{}' is not a versioned resource declared this frame", resourceDst.ToString());
    ENGINE_ASSERT(Renderer, ring->source == VersionSource::Emplaced, "EmplaceVersion: '{}' was not declared VersionSource::Emplaced", resourceDst.ToString());
    ENGINE_ASSERT(Renderer, !ring->emplaceSource.IsValid(), "EmplaceVersion: '{}' already emplaced this frame", resourceDst.ToString());
    if (ring->bImage) {
        TextureResource* src = GetTexture(resourceSrc);
        ENGINE_ASSERT(Renderer, src != nullptr, "EmplaceVersion: source texture '{}' does not exist", resourceSrc.ToString());
        src->bCanUseAliasedTexture = false;
        src->bAsyncTouched |= ring->bConcurrent;
        src->accumulatedUsage |= ring->extraUsage;
    }
    else {
        BufferResource* src = GetBuffer(resourceSrc);
        ENGINE_ASSERT(Renderer, src != nullptr, "EmplaceVersion: source buffer '{}' does not exist", resourceSrc.ToString());
        src->bCanUseAliasedBuffer = false;
        src->accumulatedUsage |= ring->extraUsage;
    }
    ring->emplaceSource = resourceSrc;
}

void RenderGraph::EmplaceVersion(const RDGTextureRing& ring, RDGTexture source)
{
    ENGINE_ASSERT(Renderer, ring.ringIndex < rings.Size(), "EmplaceVersion: invalid ring handle");
    EmplaceVersion(rings[ring.ringIndex].name, ResolveTexture(source).textureId);
}

void RenderGraph::EmplaceVersion(const RDGBufferRing& ring, RDGBuffer source)
{
    ENGINE_ASSERT(Renderer, ring.ringIndex < rings.Size(), "EmplaceVersion: invalid ring handle");
    EmplaceVersion(rings[ring.ringIndex].name, ResolveBuffer(source).bufferId);
}

bool RenderGraph::ResourceHasVersion(StringID name, uint32_t age)
{
    const ResourceRing* ring = FindRing(name);
    return ring != nullptr && age <= ring->depth && ring->versions[age].IsValid();
}

bool RenderGraph::ResourceHasBufferVersion(StringID name, VkDeviceSize size)
{
    const ResourceRing* ring = FindRing(name);
    return ring != nullptr && !ring->bImage && !ring->bTLAS && ring->bufferSize == size && ring->versions[0].IsValid();
}

void RenderGraph::ValidateAsyncHazards(uint64_t currentFrame)
{
#ifdef WDEBUG
    if (asyncPassCount == 0) { return; }

    auto asyncWritten = Core::ArenaArray<bool>(arena, physicalResources.Size());
    for (uint32_t i = 0; i < physicalResources.Size(); i++) { asyncWritten[i] = false; }

    for (uint32_t pi = 0; pi < asyncPassCount; pi++) {
        const RenderPass* pass = sortedPasses[pi];
        auto markTex = [&](uint32_t i) { if (textures[i].HasPhysical()) { asyncWritten[textures[i].physicalIndex] = true; } };
        auto markBuf = [&](uint32_t i) { if (buffers[i].HasPhysical()) { asyncWritten[buffers[i].physicalIndex] = true; } };
        for (const uint32_t i : pass->storageImageWrites) { markTex(i); }
        for (const uint32_t i : pass->imageReadWrite) { markTex(i); }
        for (const uint32_t i : pass->bufferWrites) { markBuf(i); }
        for (const uint32_t i : pass->bufferReadWrite) { markBuf(i); }
        for (const uint32_t i : pass->bufferTransferWrites) { markBuf(i); }
        for (const uint32_t i : pass->bufferTLASWrites) { markBuf(i); }
        for (const uint32_t i : pass->bufferScratchWrites) { markBuf(i); }
    }

    for (uint32_t pi = 0; pi < asyncPassCount; pi++) {
        const RenderPass* pass = sortedPasses[pi];
        auto checkWrite = [&](uint32_t physIdx, StringID id) {
            const PhysicalResource& phys = physicalResources[physIdx];
            if (phys.bIsImported || phys.bAsyncEvent) { return; }
            ENGINE_ASSERT(Renderer, !RdgFrameInFlight(currentFrame, phys.lastGraphicsFrame), "[RDG] Async pass '{}' writes '{}' while graphics from frame {} may still be using it", pass->renderPassId.ToString(), id.ToString(), phys.lastGraphicsFrame);
        };
        auto checkRead = [&](uint32_t physIdx, StringID id) {
            const PhysicalResource& phys = physicalResources[physIdx];
            if (phys.bIsImported || phys.bAsyncEvent || asyncWritten[physIdx]) { return; }
            ENGINE_ASSERT(Renderer, !RdgFrameInFlight(currentFrame, phys.lastGraphicsWriteFrame), "[RDG] Async pass '{}' reads '{}' written by graphics in frame {}, which may still be in flight", pass->renderPassId.ToString(), id.ToString(), phys.lastGraphicsWriteFrame);
        };
        auto texWrite = [&](uint32_t i) { if (textures[i].HasPhysical()) { checkWrite(textures[i].physicalIndex, textures[i].textureId); } };
        auto texRead = [&](uint32_t i) { if (textures[i].HasPhysical()) { checkRead(textures[i].physicalIndex, textures[i].textureId); } };
        auto bufWrite = [&](uint32_t i) { if (buffers[i].HasPhysical()) { checkWrite(buffers[i].physicalIndex, buffers[i].bufferId); } };
        auto bufRead = [&](uint32_t i) { if (buffers[i].HasPhysical()) { checkRead(buffers[i].physicalIndex, buffers[i].bufferId); } };
        for (const uint32_t i : pass->storageImageWrites) { texWrite(i); }
        for (const uint32_t i : pass->imageReadWrite) { texWrite(i); }
        for (const uint32_t i : pass->storageImageReads) { texRead(i); }
        for (const uint32_t i : pass->sampledImageReads) { texRead(i); }
        for (const uint32_t i : pass->bufferWrites) { bufWrite(i); }
        for (const uint32_t i : pass->bufferReadWrite) { bufWrite(i); }
        for (const uint32_t i : pass->bufferTransferWrites) { bufWrite(i); }
        for (const uint32_t i : pass->bufferTLASWrites) { bufWrite(i); }
        for (const uint32_t i : pass->bufferScratchWrites) { bufWrite(i); }
        for (const uint32_t i : pass->bufferReads) { bufRead(i); }
        for (const uint32_t i : pass->bufferTransferReads) { bufRead(i); }
        for (const uint32_t i : pass->bufferIndexRead) { bufRead(i); }
        for (const uint32_t i : pass->bufferIndirectReads) { bufRead(i); }
        for (const uint32_t i : pass->bufferIndirectCountReads) { bufRead(i); }
        for (const uint32_t i : pass->bufferTLASReads) { bufRead(i); }
        for (const uint32_t i : pass->bufferASInputReads) { bufRead(i); }
    }
#endif
}

RDGTexture RenderGraph::CreateTexture(const StringID textureId, const TextureInfo& texInfo, std::optional<VkClearValue> clearValue, bool bIsViewportScaled)
{
    TextureResource* tex = GetOrCreateTexture(textureId);

    if (tex->textureInfo.format != VK_FORMAT_UNDEFINED) {
        const bool bSameDescription = tex->textureInfo.format == texInfo.format && tex->textureInfo.width == texInfo.width && tex->textureInfo.height == texInfo.height && tex->textureInfo.mipLevels == texInfo.mipLevels
                                      && tex->textureInfo.depth == texInfo.depth;
        if (!bSameDescription) {
            ENGINE_ASSERT(Renderer, !tex->bDeclaredThisFrame, "Texture '{}' declared twice this frame with different descriptions", textureId.ToString());
            DetachTexture(*tex);
        }
    }

    ENGINE_ASSERT(Renderer, texInfo.format != VK_FORMAT_UNDEFINED, "Texture info uses undefined format");
    tex->textureInfo = texInfo;
    tex->bIsViewportScaled = bIsViewportScaled;
    tex->clear = clearValue;
    tex->bDeclaredThisFrame = true;
    return RDGTexture{tex->index};
}

void RenderGraph::DetachTexture(TextureResource& tex) const
{
    if (bDebugLogging) {
        LOG_WARN(Renderer, "Texture '{}' re-declared with a new description; previous contents dropped", tex.textureId.ToString());
    }
    tex.physicalIndex = UINT32_MAX;
    tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

void RenderGraph::DetachBuffer(BufferResource& buf) const
{
    if (bDebugLogging) {
        LOG_WARN(Renderer, "Buffer '{}' re-declared with a new description; previous contents dropped", buf.bufferId.ToString());
    }
    buf.physicalIndex = UINT32_MAX;
}

void RenderGraph::ReconcileDetachedPhysicals()
{
    for (uint32_t i = 0; i < physicalResources.Size(); ++i) {
        PhysicalResource& phys = physicalResources[i];
        if (phys.bIsImported || phys.logicalResourceIndices.IsEmpty()) { continue; }

        const bool bImage = phys.dimensions.IsImage();
        for (int32_t j = static_cast<int32_t>(phys.logicalResourceIndices.Size()) - 1; j >= 0; --j) {
            const uint32_t logical = phys.logicalResourceIndices[j];
            if ((bImage ? textures[logical].physicalIndex : buffers[logical].physicalIndex) != i) {
                phys.logicalResourceIndices.RemoveAt(j);
            }
        }

        if (phys.logicalResourceIndices.IsEmpty()) {
            phys.bCanAlias = true;
            phys.usageChain.Clear();
        }
    }
}

RDGBuffer RenderGraph::CreateBuffer(StringID bufferId, VkDeviceSize size, bool bIsViewportScaled, bool bCanAlias)
{
    BufferResource* buf = GetOrCreateBuffer(bufferId);

    if (buf->bufferInfo.size != 0 && buf->bufferInfo.size != size) {
        ENGINE_ASSERT(Renderer, !buf->bDeclaredThisFrame, "Buffer '{}' declared twice this frame at different sizes", bufferId.ToString());
        DetachBuffer(*buf);
    }

    buf->bufferInfo.size = size;
    buf->bCanUseAliasedBuffer = bCanAlias;
    buf->bIsViewportScaled = bIsViewportScaled;
    buf->bDeclaredThisFrame = true;
    return RDGBuffer{buf->index};
}

RDGBuffer RenderGraph::CreateBufferAligned(StringID bufferId, VkDeviceSize size, VkDeviceSize minAlignment, bool bIsViewportScaled, bool bCanAlias)
{
    BufferResource* buf = GetOrCreateBuffer(bufferId);

    if (buf->bufferInfo.size != 0 && (buf->bufferInfo.size != size || buf->minAlignment != minAlignment)) {
        ENGINE_ASSERT(Renderer, !buf->bDeclaredThisFrame, "Buffer '{}' declared twice this frame with different descriptions", bufferId.ToString());
        DetachBuffer(*buf);
    }

    buf->bufferInfo.size = size;
    buf->minAlignment = minAlignment;
    buf->bCanUseAliasedBuffer = bCanAlias;
    buf->bIsViewportScaled = bIsViewportScaled;
    buf->bDeclaredThisFrame = true;
    return RDGBuffer{buf->index};
}

RDGTexture RenderGraph::ImportTexture(StringID textureId,
                                VkImage image,
                                VkImageView view,
                                const TextureInfo& info,
                                VkImageUsageFlags usage,
                                VkImageLayout initialLayout,
                                VkPipelineStageFlags2 initialStage,
                                VkImageLayout finalLayout,
                                bool bIsSwapchain)
{
    TextureResource* tex = GetOrCreateTexture(textureId);
    tex->textureInfo = info;
    tex->accumulatedUsage = usage;

    if (!tex->HasPhysical()) {
        uint32_t foundIndex = UINT32_MAX;
        for (uint32_t i = 0; i < physicalResources.Size(); i++) {
            auto& phys = physicalResources[i];
            if (phys.bIsImported && phys.image == image) {
                foundIndex = i;
                ENGINE_ASSERT(Renderer, phys.dimensions.format == info.format, "Reimported image format mismatch");
                ENGINE_ASSERT(Renderer, phys.dimensions.width == info.width, "Reimported image width mismatch");
                ENGINE_ASSERT(Renderer, phys.dimensions.height == info.height, "Reimported image height mismatch");
                ENGINE_ASSERT(Renderer, phys.dimensions.levels == info.mipLevels, "Reimported image mip level mismatch");
                break;
            }
        }

        if (foundIndex != UINT32_MAX) {
            tex->physicalIndex = foundIndex;
        }
        else {
            tex->physicalIndex = physicalResources.Size();
            physicalResources.EmplaceBack();
            auto& phys = physicalResources[tex->physicalIndex];
            phys.image = image;
            phys.imageView = view;
            phys.mipViews[0] = view;
            phys.bIsImported = true;
            phys.bIsSwapchain = bIsSwapchain;

            phys.dimensions.type = ResourceDimensions::Type::Image;
            phys.dimensions.format = info.format;
            phys.dimensions.width = info.width;
            phys.dimensions.height = info.height;
            phys.dimensions.depth = 1;
            phys.dimensions.levels = info.mipLevels;
            phys.dimensions.layers = 1;
            phys.dimensions.samples = 1;
        }
    }

    auto& phys = physicalResources[tex->physicalIndex];
    tex->layout = initialLayout;
    phys.event.stages = initialStage;
    phys.event.access = VK_ACCESS_2_NONE;

    // Imported textures never go through the accumulated-usage compile path
    phys.dimensions.imageUsage |= usage;
    phys.aspect = VkHelpers::GetImageAspect(info.format);
    phys.dimensions.resourceId = textureId;
    phys.usageChain.Clear();
    tex->finalLayout = finalLayout;
    return RDGTexture{tex->index};
}

RDGBuffer RenderGraph::ImportBufferNoBarrier(StringID bufferId, VkBuffer buffer, VkDeviceAddress address, const BufferInfo& info)
{
    BufferResource* buf = GetOrCreateBuffer(bufferId);
    buf->bufferInfo = info;
    buf->accumulatedUsage = info.usage;
    if (!buf->HasPhysical()) {
        uint32_t foundIndex = UINT32_MAX;
        for (uint32_t i = 0; i < physicalResources.Size(); i++) {
            auto& phys = physicalResources[i];
            if (phys.bIsImported && phys.buffer == buffer) {
                foundIndex = i;
                ENGINE_ASSERT(Renderer, phys.dimensions.bufferSize == info.size, "Reimported buffer size mismatch");
                ENGINE_ASSERT(Renderer, phys.dimensions.bufferUsage == info.usage, "Reimported buffer usage mismatch");
                ENGINE_ASSERT(Renderer, phys.bufferAddress == address, "Reimported buffer address mismatch");
                ENGINE_ASSERT(Renderer, phys.addressRetrieved, "Reimported buffer not marked as address retrieved");
                break;
            }
        }

        if (foundIndex != UINT32_MAX) {
            buf->physicalIndex = foundIndex;
        }
        else {
            buf->physicalIndex = physicalResources.Size();
            physicalResources.EmplaceBack();
            auto& phys = physicalResources[buf->physicalIndex];
            phys.buffer = buffer;
            phys.bufferAddress = address;
            phys.bIsImported = true;

            phys.dimensions.type = ResourceDimensions::Type::Buffer;
            phys.dimensions.bufferSize = info.size;
            phys.dimensions.bufferUsage = info.usage;
        }
    }

    auto& phys = physicalResources[buf->physicalIndex];
    phys.dimensions.resourceId = bufferId;
    phys.usageChain.Clear();
    phys.bDisableBarriers = true;
    return RDGBuffer{buf->index};
}

RDGBuffer RenderGraph::ImportBuffer(StringID bufferId, VkBuffer buffer, VkDeviceAddress address, const BufferInfo& info, PipelineEvent initialState)
{
    BufferResource* buf = GetOrCreateBuffer(bufferId);
    buf->bufferInfo = info;
    buf->accumulatedUsage = info.usage;
    if (!buf->HasPhysical()) {
        uint32_t foundIndex = UINT32_MAX;
        for (uint32_t i = 0; i < physicalResources.Size(); i++) {
            auto& phys = physicalResources[i];
            if (phys.bIsImported && phys.buffer == buffer) {
                foundIndex = i;
                ENGINE_ASSERT(Renderer, phys.dimensions.bufferSize == info.size, "Reimported buffer size mismatch");
                ENGINE_ASSERT(Renderer, phys.dimensions.bufferUsage == info.usage, "Reimported buffer usage mismatch");
                ENGINE_ASSERT(Renderer, phys.bufferAddress == address, "Reimported buffer address mismatch");
                ENGINE_ASSERT(Renderer, phys.addressRetrieved, "Reimported buffer not marked as address retrieved");
                break;
            }
        }

        if (foundIndex != UINT32_MAX) {
            buf->physicalIndex = foundIndex;
        }
        else {
            buf->physicalIndex = physicalResources.Size();
            physicalResources.EmplaceBack();
            auto& phys = physicalResources[buf->physicalIndex];
            phys.buffer = buffer;
            phys.bufferAddress = address;
            phys.bIsImported = true;

            phys.dimensions.type = ResourceDimensions::Type::Buffer;
            phys.dimensions.bufferSize = info.size;
            phys.dimensions.bufferUsage = info.usage;
        }
    }

    auto& phys = physicalResources[buf->physicalIndex];
    phys.event.stages = initialState.stages;
    phys.event.access = initialState.access;
    phys.dimensions.resourceId = bufferId;
    phys.usageChain.Clear();
    phys.bDisableBarriers = false;
    return RDGBuffer{buf->index};
}

RDGTexture RenderGraph::FindTexture(StringID textureId)
{
    const uint32_t* idx = textureNameToIndex.Find(textureId);
    return idx ? RDGTexture{*idx} : RDGTexture{};
}

RDGBuffer RenderGraph::FindBuffer(StringID bufferId)
{
    const uint32_t* idx = bufferNameToIndex.Find(bufferId);
    return idx ? RDGBuffer{*idx} : RDGBuffer{};
}

TextureResource& RenderGraph::ResolveTexture(RDGTexture texture)
{
    ENGINE_ASSERT(Renderer, texture.index < textures.Size(), "[RDG] Invalid texture handle {} ({} textures this frame)", texture.index, textures.Size());
    return textures[texture.index];
}

BufferResource& RenderGraph::ResolveBuffer(RDGBuffer buffer)
{
    ENGINE_ASSERT(Renderer, buffer.index < buffers.Size(), "[RDG] Invalid buffer handle {} ({} buffers this frame)", buffer.index, buffers.Size());
    return buffers[buffer.index];
}

VkImage RenderGraph::GetImageHandle(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].image;
}

VkImageView RenderGraph::GetImageViewHandle(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].imageView;
}

VkImageView RenderGraph::GetImageViewMipHandle(RDGTexture texture, uint32_t mipLevel)
{
    ENGINE_ASSERT(Renderer, mipLevel < RDG_MAX_MIP_LEVELS, "Mip level out of range");
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].mipViews[mipLevel];
}

VkImageView RenderGraph::GetDepthOnlyImageViewHandle(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    const PhysicalResource& phys = physicalResources[tex.physicalIndex];
    if (phys.aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
        return phys.imageView;
    }
    ENGINE_ASSERT(Renderer, phys.depthOnlyView != VK_NULL_HANDLE, "Texture has no depth only view");
    return phys.depthOnlyView;
}

VkImageView RenderGraph::GetStencilOnlyImageViewHandle(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    const PhysicalResource& phys = physicalResources[tex.physicalIndex];
    if (phys.aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
        return phys.imageView;
    }
    ENGINE_ASSERT(Renderer, phys.stencilOnlyView != VK_NULL_HANDLE, "Texture has no stencil only view");
    return phys.stencilOnlyView;
}

const ResourceDimensions& RenderGraph::GetImageDimensions(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].dimensions;
}

VkImageAspectFlags RenderGraph::GetImageAspect(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].aspect;
}

void RenderGraph::ValidatePassDeclaresTexture(uint32_t textureIndex)
{
#ifdef WDEBUG
    if (currentRecordingPass == nullptr || currentRecordingPass->DeclaresTexture(textureIndex) || currentRecordingPass->ReferencesTexture(textureIndex)) {
        return;
    }
    LOG_ERROR(Renderer, "[RDG] Pass '{}' fetched texture '{}' without declaring it (lifetimes/aliasing/barriers are wrong); frame marked corrupted", currentRecordingPass->renderPassId.ToString(), textures[textureIndex].textureId.ToString());
    bFrameCorrupted = true;
#endif
}

void RenderGraph::ValidatePassDeclaresBuffer(uint32_t bufferIndex)
{
#ifdef WDEBUG
    if (currentRecordingPass == nullptr || currentRecordingPass->DeclaresBuffer(bufferIndex) || currentRecordingPass->ReferencesBuffer(bufferIndex)) {
        return;
    }
    LOG_ERROR(Renderer, "[RDG] Pass '{}' fetched buffer '{}' without declaring it (lifetimes/aliasing/barriers are wrong); frame marked corrupted", currentRecordingPass->renderPassId.ToString(), buffers[bufferIndex].bufferId.ToString());
    bFrameCorrupted = true;
#endif
}

uint32_t RenderGraph::GetSampledImageViewDescriptorIndex(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ValidatePassDeclaresTexture(texture.index);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].sampledDescriptorHandle.index;
}

uint32_t RenderGraph::GetStorageImageViewDescriptorIndex(RDGTexture texture, uint32_t mipLevel)
{
    const TextureResource& tex = ResolveTexture(texture);
    ValidatePassDeclaresTexture(texture.index);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    return physicalResources[tex.physicalIndex].storageMipDescriptorHandles[mipLevel].index;
}

uint32_t RenderGraph::GetDepthOnlySampledImageViewDescriptorIndex(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ValidatePassDeclaresTexture(texture.index);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    const PhysicalResource& phys = physicalResources[tex.physicalIndex];
    if (phys.aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
        return phys.sampledDescriptorHandle.index;
    }
    ENGINE_ASSERT(Renderer, phys.depthOnlyDescriptorHandle.IsValid(), "Texture has no depth only descriptor");
    return phys.depthOnlyDescriptorHandle.index;
}

uint32_t RenderGraph::GetStencilOnlyStorageImageViewDescriptorIndex(RDGTexture texture)
{
    const TextureResource& tex = ResolveTexture(texture);
    ValidatePassDeclaresTexture(texture.index);
    ENGINE_ASSERT(Renderer, tex.HasPhysical(), "Texture '{}' has no physical resource", tex.textureId.ToString());
    const PhysicalResource& phys = physicalResources[tex.physicalIndex];
    if (phys.aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
        return phys.sampledDescriptorHandle.index;
    }
    ENGINE_ASSERT(Renderer, phys.stencilOnlyDescriptorHandle.IsValid(), "Texture has no stencil only descriptor");
    return phys.stencilOnlyDescriptorHandle.index;
}

VkBuffer RenderGraph::GetBufferHandle(RDGBuffer buffer)
{
    const BufferResource& buf = ResolveBuffer(buffer);
    ValidatePassDeclaresBuffer(buffer.index);
    ENGINE_ASSERT(Renderer, buf.HasPhysical(), "Buffer '{}' has no physical resource", buf.bufferId.ToString());
    return physicalResources[buf.physicalIndex].buffer;
}

VkDeviceAddress RenderGraph::GetBufferAddress(RDGBuffer buffer)
{
    const BufferResource& buf = ResolveBuffer(buffer);
    ValidatePassDeclaresBuffer(buffer.index);
    ENGINE_ASSERT(Renderer, buf.HasPhysical(), "Buffer '{}' has no physical resource", buf.bufferId.ToString());

    PhysicalResource& phys = physicalResources[buf.physicalIndex];
    ENGINE_ASSERT(Renderer, (phys.dimensions.bufferUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0, "[RDG] Pass '{}' fetched the address of buffer '{}' but its physical '{}' was created without device-address usage ({:#x})",
                  currentRecordingPass ? currentRecordingPass->renderPassId.ToString() : "<none>", buf.bufferId.ToString(), phys.debugName.c_str(), static_cast<uint32_t>(phys.dimensions.bufferUsage));

    if (!phys.addressRetrieved) {
        phys.bufferAddress = allocFns.getBufferDeviceAddress(context, phys.buffer);
        phys.addressRetrieved = true;
    }
    return phys.bufferAddress;
}

VkDeviceAddress RenderGraph::TryGetBufferAddress(RDGBuffer buffer)
{
    if (!buffer.IsValid()) { return 0; }
    const BufferResource& buf = ResolveBuffer(buffer);
    if (!buf.HasPhysical()) { return 0; }
    ValidatePassDeclaresBuffer(buffer.index);

    PhysicalResource& phys = physicalResources[buf.physicalIndex];
    if (!phys.addressRetrieved) {
        phys.bufferAddress = allocFns.getBufferDeviceAddress(context, phys.buffer);
        phys.addressRetrieved = true;
    }
    return phys.bufferAddress;
}

PipelineEvent RenderGraph::GetBufferState(RDGBuffer buffer)
{
    const BufferResource& buf = ResolveBuffer(buffer);
    ENGINE_ASSERT(Renderer, buf.HasPhysical(), "Buffer '{}' has no physical resource", buf.bufferId.ToString());
    return physicalResources[buf.physicalIndex].event;
}


UploadAllocation RenderGraph::AllocateTransient(size_t size)
{
    TransientUploadArena& arena = uploadArenas[currentFrameIndex];
    size_t offset = arena.allocator.Allocate(size, 64);

    if (offset == SIZE_MAX) {
        size_t required = arena.allocator.GetUsed() + size + 64;
        size_t newSize = std::max(arena.size * 2, required);
        RecreateTransientArena(currentFrameIndex, newSize);
        offset = arena.allocator.Allocate(size, 64);
        ENGINE_ASSERT(Renderer, offset != SIZE_MAX, "Still OOM after transient arena resize");
    }

    return {
        .ptr = static_cast<char*>(arena.mappedData) + offset,
        .address = arena.address + offset,
        .offset = offset
    };
}

void RenderGraph::RecreateTransientArena(uint32_t frameIndex, size_t newSize)
{
    TransientUploadArena& arena = uploadArenas[frameIndex];
    ENGINE_ASSERT(Renderer, newSize >= arena.size || arena.allocator.GetUsed() == 0, "Transient arena may only shrink while empty");
    Core::LinearAllocator newAllocator = newSize >= arena.size ? Core::LinearAllocator::CreateExpanded(arena.allocator, newSize)
                                                               : Core::LinearAllocator(newSize, arena.allocator.GetName());

    VkBufferCreateInfo bufferInfo = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.usage = VK_BUFFER_USAGE_2_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT;
    bufferInfo.size = newSize;
    VmaAllocationCreateInfo vmaAllocInfo = {};
    vmaAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    vmaAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

    auto newAlloc = allocFns.createBuffer(context, bufferInfo, vmaAllocInfo); {
        auto debugName = Core::InlineString<>("rdgFrameBufferUploader_");
        debugName.Append(frameIndex);
        allocFns.setDebugName(context, VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(newAlloc.buffer), debugName.c_str());
    }

    LOG_INFO(Renderer, "Transient upload arena {}: {} -> {} KiB", frameIndex, arena.size / 1024, newSize / 1024);
    memcpy(newAlloc.mappedData, arena.mappedData, arena.allocator.GetUsed());
    allocFns.destroyBuffer(context, arena.buffer, arena.bufferAllocation);

    arena.buffer = newAlloc.buffer;
    arena.bufferAllocation = newAlloc.allocation;
    arena.mappedData = newAlloc.mappedData;
    arena.address = allocFns.getBufferDeviceAddress(context, newAlloc.buffer);
    arena.allocator = newAllocator;
    arena.size = newSize;
}

void RenderGraph::RegisterHostBuffer(StringID name, VkBufferUsageFlags usage)
{
    for (auto& entry : hostBuffers) {
        if (entry.name == name) {
            entry.usage |= usage;
            return;
        }
    }
    HostBufferSlots& entry = hostBuffers.EmplaceBack();
    entry.name = name;
    entry.stagingRegions = Core::Vector<VkBufferCopy2>(alloc, Core::AllocTag::Render);

    entry.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
}

// The device supporting REBAR does not guarantee this allocation got it: VMA falls back to system memory when the preferred heap is exhausted.
static bool IsREBAR(VmaAllocator allocator, VmaAllocation allocation)
{
    if (!VulkanContext::deviceInfo.bREBAR) { return false; }

    VmaAllocationInfo allocInfo{};
    vmaGetAllocationInfo(allocator, allocation, &allocInfo);
    if (allocInfo.pMappedData == nullptr) { return false; }

    VkMemoryPropertyFlags props = 0;
    vmaGetAllocationMemoryProperties(allocator, allocation, &props);
    return (props & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
}

bool RenderGraph::EnsureHostBufferCapacity(StringID name, VkDeviceSize requiredSize)
{
    for (auto& entry : hostBuffers) {
        if (entry.name != name) { continue; }

        HostBuffer& slot = entry.slots[entry.SlotIndex(currentFrameIndex)];
        if (requiredSize <= slot.capacity) { return false; }
        const VkDeviceSize capacity = std::max<VkDeviceSize>(HOST_BUFFER_MIN_CAPACITY, NextPowerOfTwo(requiredSize));

        // The only BAR read, once per mirrored buffer at first growth while the old capacity is tiny.
        if (entry.bMirrored && entry.mirror.IsEmpty() && slot.mappedData != nullptr) {
            entry.mirror = Core::HeapArray<uint8_t>(alloc, Core::AllocTag::Render, slot.capacity);
            memcpy(entry.mirror.Data(), slot.mappedData, slot.capacity);
        }
        if (!entry.mirror.IsEmpty() && entry.mirror.Size() < capacity) {
            Core::HeapArray<uint8_t> grown(alloc, Core::AllocTag::Render, capacity);
            memcpy(grown.Data(), entry.mirror.Data(), entry.mirror.Size());
            entry.mirror = std::move(grown);
        }

        if (slot.buffer != VK_NULL_HANDLE) {
            RetireBuffer(slot.buffer, slot.allocation);
            slot = {};
        }

        VkBufferCreateInfo bufferInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = capacity;
        bufferInfo.usage = entry.usage;
        VmaAllocationCreateInfo vmaInfo{};
        vmaInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (VulkanContext::deviceInfo.bREBAR) {
            vmaInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }

        auto _alloc = allocFns.createBuffer(context, bufferInfo, vmaInfo);
        slot.buffer = _alloc.buffer;
        slot.allocation = _alloc.allocation;
        slot.capacity = capacity;

        VkBufferDeviceAddressInfo addrInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = slot.buffer};
        slot.address = vkGetBufferDeviceAddress(context->device, &addrInfo);

        slot.bREBAR = IsREBAR(context->allocator, slot.allocation);
        slot.mappedData = slot.bREBAR ? _alloc.mappedData : nullptr;
        if (slot.mappedData == nullptr && entry.mirror.IsEmpty()) {
            entry.mirror = Core::HeapArray<uint8_t>(alloc, Core::AllocTag::Render, capacity);
        }
        slot.bContentsValid = !entry.mirror.IsEmpty();
        if (slot.mappedData != nullptr && slot.bContentsValid) {
            const size_t seedSize = entry.mirror.Size() < capacity ? entry.mirror.Size() : capacity;
            memcpy(slot.mappedData, entry.mirror.Data(), seedSize);
        }
        LOG_INFO(Renderer, "Host buffer '{}' slot {}: {}, {} KiB", name.ToString(), entry.SlotIndex(currentFrameIndex), slot.bREBAR ? "REBAR" : "staged upload", capacity / 1024);
        return true;
    }
    ENGINE_ASSERT(Renderer, false, "EnsureHostBufferCapacity: buffer '{}' not registered", name.ToString());
    return false;
}

void RenderGraph::RetireBuffer(VkBuffer buffer, VmaAllocation allocation)
{
    // ImportBuffer dedupes by raw handle; detach before a new allocation can reuse this handle value.
    for (auto& phys : physicalResources) {
        if (phys.bIsImported && phys.buffer == buffer) {
            phys.buffer = VK_NULL_HANDLE;
            phys.bufferAddress = 0;
            phys.addressRetrieved = false;
        }
    }

    RetiredBuffer& retired = retiredBuffers.EmplaceBack();
    retired.buffer = buffer;
    retired.allocation = allocation;
    retired.framesRemaining = Render::FRAME_BUFFER_COUNT + 1;
}

HostBufferWrite RenderGraph::OpenHostBufferMirrored(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage)
{
    return OpenPersistentHostBuffer(name, size, extraUsage, false);
}

HostBufferWrite RenderGraph::OpenHostBufferShared(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage)
{
    return OpenPersistentHostBuffer(name, size, extraUsage, true);
}

HostBufferWrite RenderGraph::OpenPersistentHostBuffer(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage, bool bShared)
{
    ENGINE_ASSERT(Renderer, size > 0, "OpenHostBuffer: buffer '{}' requested with zero size", name.ToString());

    RegisterHostBuffer(name, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | extraUsage);
    GetHostBufferSlots(name).bMirrored = true;
    GetHostBufferSlots(name).bShared = bShared;

    const bool bReallocated = EnsureHostBufferCapacity(name, size);
    ImportHostBuffer(name);

    HostBufferSlots& entry = GetHostBufferSlots(name);
    HostBuffer& slot = entry.slots[entry.SlotIndex(currentFrameIndex)];
    slot.bContentsValid = true;
    if (slot.mappedData != nullptr) {
        return {.buffer = FindBuffer(name), .mapped = slot.mappedData, .mirror = entry.mirror.IsEmpty() ? nullptr : entry.mirror.Data()};
    }

    const bool bFullCopy = bReallocated || copyRegionsPipeline == VK_NULL_HANDLE;
    QueueHostBufferStagingCopy(name, size, bFullCopy);
    return {
        .buffer = FindBuffer(name),
        .mapped = nullptr,
        .mirror = entry.mirror.Data(),
        .regions = bFullCopy ? nullptr : &entry.stagingRegions,
    };
}

HostBufferMapping RenderGraph::OpenHostBuffer(StringID name, VkDeviceSize size, VkBufferUsageFlags extraUsage)
{
    ENGINE_ASSERT(Renderer, size > 0, "OpenHostBuffer: buffer '{}' requested with zero size", name.ToString());

    RegisterHostBuffer(name, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | extraUsage);
    EnsureHostBufferCapacity(name, size);
    ImportHostBuffer(name);

    HostBufferSlots& entry = GetHostBufferSlots(name);
    HostBuffer& slot = entry.slots[currentFrameIndex];
    slot.bContentsValid = true;
    if (slot.mappedData != nullptr) {
        return {.buffer = FindBuffer(name), .data = slot.mappedData};
    }

    // No REBAR, so the write lands in the mirror and a copy carries it into the slot.
    QueueHostBufferStagingCopy(name, size, true);
    return {.buffer = FindBuffer(name), .data = entry.mirror.Data()};
}

void RenderGraph::QueueHostBufferStagingCopy(StringID name, VkDeviceSize size, bool bFullCopy)
{
    const size_t srcOffset = bFullCopy ? AllocateTransient(size).offset : 0;

    HostBufferSlots& entry = GetHostBufferSlots(name);
    entry.stagingRegions.Clear();
    entry.bStagingFullCopy = bFullCopy;
    entry.bStagingQueued = true;

    auto passName = Core::InlineString<64>("Upload ");
    passName.Append(name.ToString());
    RenderPass& pass = AddPass(StringID(passName.c_str(), passName.Size()), bFullCopy ? VK_PIPELINE_STAGE_2_COPY_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, RenderCategory::Upload);
    const RDGBuffer target = FindBuffer(name);
    if (bFullCopy) { pass.WriteTransferBuffer(target); }
    else { pass.WriteBuffer(target); }
    pass.Execute([name, target, srcOffset, size](VkCommandBuffer cmd, VulkanContext*, RenderGraph& graph) {
        HostBufferSlots& slots = graph.GetHostBufferSlots(name);
        const auto* mirror = slots.mirror.Data();
        auto* staging = static_cast<uint8_t*>(graph.GetTransientUploadMapped());

        if (slots.bStagingFullCopy) {
            memcpy(staging + srcOffset, mirror, size);
            VkBufferCopy2 copy{
                .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
                .srcOffset = srcOffset,
                .dstOffset = 0,
                .size = size,
            };
            VkCopyBufferInfo2 copyInfo{
                .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
                .srcBuffer = graph.GetTransientUploadBuffer(),
                .dstBuffer = graph.GetBufferHandle(target),
                .regionCount = 1,
                .pRegions = &copy,
            };
            vkCmdCopyBuffer2(cmd, &copyInfo);
            return;
        }

        const auto regionCount = static_cast<uint32_t>(slots.stagingRegions.Size());
        if (regionCount == 0) { return; }
        auto* table = reinterpret_cast<CopyRegion*>(staging + slots.stagingTableOffset);
        for (uint32_t i = 0; i < regionCount; ++i) {
            const VkBufferCopy2& region = slots.stagingRegions[i];
            memcpy(staging + region.srcOffset, mirror + region.dstOffset, region.size);
            table[i] = {.sourceWord = static_cast<uint32_t>(region.srcOffset / 4), .destinationWord = static_cast<uint32_t>(region.dstOffset / 4), .wordCount = static_cast<uint32_t>(region.size / 4)};
        }
        const CopyRegionsPushConstant pc{
            .regions = graph.GetTransientUploadAddress() + slots.stagingTableOffset,
            .source = graph.GetTransientUploadAddress(),
            .destination = graph.GetBufferAddress(target),
            .regionCount = regionCount,
        };
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, graph.copyRegionsPipeline);
        vkCmdPushConstants(cmd, graph.copyRegionsLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, std::min(regionCount, COPY_REGIONS_MAX_GROUPS_X), (regionCount + COPY_REGIONS_MAX_GROUPS_X - 1) / COPY_REGIONS_MAX_GROUPS_X, 1);
    });
}

void RenderGraph::AllocateHostBufferStaging()
{
    for (HostBufferSlots& entry : hostBuffers) {
        const bool bQueued = entry.bStagingQueued;
        entry.bStagingQueued = false;
        if (!bQueued || entry.bStagingFullCopy || entry.stagingRegions.IsEmpty()) { continue; }

        const VkBufferCopy2& last = entry.stagingRegions.Back();
        const VkDeviceSize dataBytes = (last.srcOffset + last.size + alignof(CopyRegion) - 1) & ~static_cast<VkDeviceSize>(alignof(CopyRegion) - 1);
        const size_t base = AllocateTransient(dataBytes + entry.stagingRegions.Size() * sizeof(CopyRegion)).offset;
        entry.stagingTableOffset = base + dataBytes;
        for (VkBufferCopy2& region : entry.stagingRegions) {
            ENGINE_ASSERT(Renderer, (region.dstOffset | region.size) % 4 == 0, "Host buffer '{}' write at {} of {} bytes is not word aligned", entry.name.ToString(), region.dstOffset, region.size);
            region.srcOffset += base;
        }
    }
}

HostBufferSlots& RenderGraph::GetHostBufferSlots(StringID name)
{
    for (auto& entry : hostBuffers) {
        if (entry.name == name) { return entry; }
    }
    ENGINE_ASSERT(Renderer, false, "GetHostBufferSlots: buffer '{}' not registered", name.ToString());
    static HostBufferSlots dummy{};
    return dummy;
}

HostBuffer& RenderGraph::GetHostBuffer(StringID name)
{
    for (auto& entry : hostBuffers) {
        if (entry.name == name) { return entry.slots[entry.SlotIndex(currentFrameIndex)]; }
    }
    ENGINE_ASSERT(Renderer, false, "GetHostBuffer: buffer '{}' not registered", name.ToString());
    static HostBuffer dummy{};
    return dummy;
}

void RenderGraph::ImportHostBuffer(StringID name)
{
    for (const auto& entry : hostBuffers) {
        if (entry.name != name) { continue; }
        const HostBuffer& slot = entry.slots[entry.SlotIndex(currentFrameIndex)];
        if (slot.buffer == VK_NULL_HANDLE) {
            LOG_WARN(Renderer, "ImportHostBuffer: Attempted to import a persistent buffer that does not exist.");
            return;
        }
        const BufferInfo info{.size = slot.capacity, .usage = entry.usage};
        ImportBuffer(name, slot.buffer, slot.address, info, entry.bShared ? PipelineEvent{} : slot.lastState);
        return;
    }
    ENGINE_ASSERT(Renderer, false, "ImportHostBuffer: buffer '{}' not registered", name.ToString());
}

VkAccelerationStructureKHR RenderGraph::GetAccelerationStructureHandle(RDGBuffer tlas)
{
    if (!tlas.IsValid()) { return VK_NULL_HANDLE; }
    const BufferResource& buf = ResolveBuffer(tlas);
    if (!buf.HasPhysical()) { return VK_NULL_HANDLE; }
    return physicalResources[buf.physicalIndex].accelerationStructure;
}

uint32_t RenderGraph::GetAccelerationStructureDescriptorIndex(RDGBuffer tlas)
{
    if (!tlas.IsValid()) { return ~0u; }
    const BufferResource& buf = ResolveBuffer(tlas);
    if (!buf.HasPhysical()) { return ~0u; }
    ValidatePassDeclaresBuffer(buf.index);
    const PhysicalResource& phys = physicalResources[buf.physicalIndex];
    return phys.asDescriptorHandle.IsValid() ? phys.asDescriptorHandle.index : ~0u;
}



void RenderGraph::ExportGraphviz()
{
    auto StageColor = [](VkPipelineStageFlags2 stages) -> const char* {
        if (stages & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT) { return "#f8cecc"; }
        if (stages & (VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT)) { return "#fff2cc"; }
        if (stages & (VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT)) { return "#dae8fc"; }
        if (stages & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) { return "#d5e8d4"; }
        return "#f5f5f5";
    };

    Core::ArenaString dot(arena, 65536);
    dot.Append("digraph RDG {\n");
    dot.Append("    rankdir=TB;\n");
    dot.Append("    splines=ortho;\n");
    dot.Append("    nodesep=0.5;\n");
    dot.Append("    ranksep=1.0;\n");
    dot.Append("    node [shape=box fontname=\"Consolas\" style=filled];\n\n");

    // Legend
    dot.Append("    subgraph cluster_legend {\n");
    dot.Append("        label=\"Legend\"; fontname=\"Consolas\"; style=filled; fillcolor=\"#ffffff\";\n");
    dot.Append("        legend_graphics  [label=\"Graphics\"     fillcolor=\"#dae8fc\"];\n");
    dot.Append("        legend_compute   [label=\"Compute\"      fillcolor=\"#d5e8d4\"];\n");
    dot.Append("        legend_transfer  [label=\"Transfer/Copy/Clear\" fillcolor=\"#fff2cc\"];\n");
    dot.Append("        legend_heavy     [label=\"All Graphics (heavy)\" fillcolor=\"#f8cecc\"];\n");
    dot.Append("        legend_unknown   [label=\"Unknown\"      fillcolor=\"#f5f5f5\"];\n");
    dot.Append("        legend_graphics -> legend_compute -> legend_transfer -> legend_heavy -> legend_unknown [style=invis];\n");
    dot.Append("    }\n\n");

    // Node declarations with wave label and stage color
    for (const RenderPass* pass : sortedPasses) {
        dot.Append("    \"");
        dot.Append(pass->renderPassId.ToString());
        dot.Append("\" [label=\"");
        dot.Append(pass->renderPassId.ToString());
        dot.Append("\\nwave ");
        dot.Append(pass->waveIndex);
        dot.Append("\" fillcolor=\"");
        dot.Append(StageColor(pass->stages));
        dot.Append("\"];\n");
    }

    dot.Append("\n");

    // One subgraph per wave so Graphviz ranks them on the same row
    for (uint32_t w = 0; w + 1 < waveOffsets.Size(); w++) {
        const uint32_t start = waveOffsets[w];
        const uint32_t end = waveOffsets[w + 1];

        dot.Append("    { rank=same;");
        for (uint32_t i = start; i < end; i++) {
            dot.Append(" \"");
            dot.Append(sortedPasses[i]->renderPassId.ToString());
            dot.Append("\";");
        }
        dot.Append(" }\n");
    }

    dot.Append("\n");

    // One edge per unique src->dst pair; outEdges may contain duplicates from multiple shared resources
    for (const RenderPass* pass : sortedPasses) {
        uint32_t lastEmitted = UINT32_MAX;
        for (const uint32_t neighborIdx : pass->outEdges) {
            if (neighborIdx == lastEmitted) { continue; }
            lastEmitted = neighborIdx;
            const RenderPass* neighbor = passes[neighborIdx];
            dot.Append("    \"");
            dot.Append(pass->renderPassId.ToString());
            dot.Append("\" -> \"");
            dot.Append(neighbor->renderPassId.ToString());
            dot.Append("\";\n");
        }
    }

    dot.Append("}\n");

    const Core::Path outPath = Platform::GetVisualizationPath() / "rdg.dot";
    Platform::WriteFile(outPath, dot.c_str(), dot.Size());
}

void RenderGraph::LogImageBarrier(StringID textureId, const VkImageMemoryBarrier2& barrier, uint32_t physicalIndex) const
{
    if (!bDebugLogging) return;

    auto LayoutToString = [](VkImageLayout layout) -> const char* {
        switch (layout) {
            case VK_IMAGE_LAYOUT_UNDEFINED: return "UNDEFINED";
            case VK_IMAGE_LAYOUT_GENERAL: return "GENERAL";
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return "TRANSFER_SRC";
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return "TRANSFER_DST";
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return "SHADER_READ_ONLY";
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return "COLOR_ATTACHMENT";
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return "DEPTH_STENCIL_ATTACHMENT";
            case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL: return "DEPTH_ATTACHMENT";
            case VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL: return "STENCIL_ATTACHMENT";
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return "DEPTH_STENCIL_READ_ONLY";
            case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL: return "DEPTH_READ_ONLY";
            case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: return "PRESENT_SRC";
            default: return "UNKNOWN";
        }
    };

    LOG_INFO(Renderer, "  [BARRIER] {} ({}): {} -> {}", textureId.ToString(), physicalIndex, LayoutToString(barrier.oldLayout), LayoutToString(barrier.newLayout));
}

void RenderGraph::LogBufferBarrier(StringID bufferId, VkAccessFlags2 access) const
{
    if (!bDebugLogging) return;

    const char* accessType = "read";
    if (access & (VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT)) {
        accessType = "write";
    }

    LOG_INFO(Renderer, "  [BUFFER BARRIER] {} ({})", bufferId.ToString(), accessType);
}


TextureResource* RenderGraph::GetTexture(StringID imageId)
{
    if (uint32_t* idx = textureNameToIndex.Find(imageId)) {
        return &textures[*idx];
    }
    return nullptr;
}

TextureResource* RenderGraph::GetOrCreateTexture(StringID textureId)
{
    if (uint32_t* idx = textureNameToIndex.Find(textureId)) {
        return &textures[*idx];
    }

    uint32_t index = textures.Size();
    textures.PushBack(TextureResource{
        .textureId = textureId,
        .index = index,
    });
    textureNameToIndex[textureId] = index;

    return &textures[index];
}

BufferResource* RenderGraph::GetBuffer(const StringID bufferId)
{
    if (uint32_t* idx = bufferNameToIndex.Find(bufferId)) {
        return &buffers[*idx];
    }
    return nullptr;
}

BufferResource* RenderGraph::GetOrCreateBuffer(StringID bufferId)
{
    if (uint32_t* idx = bufferNameToIndex.Find(bufferId)) {
        return &buffers[*idx];
    }

    uint32_t index = buffers.Size();
    buffers.PushBack(BufferResource{
        .bufferId = bufferId,
        .index = index,
    });
    bufferNameToIndex[bufferId] = index;

    return &buffers[index];
}

RenderGraphAllocFns::ImageAlloc RenderGraphAllocFns::DefaultCreateImage(const VulkanContext* context, const VkImageCreateInfo& imageInfo)
{
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationCreateInfo allocInfo = {};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VK_CHECK(vmaCreateImage(context->allocator, &imageInfo, &allocInfo, &image, &alloc, nullptr));
    return {image, alloc};
}

VkImageView RenderGraphAllocFns::DefaultCreateImageView(const VulkanContext* context, const VkImageViewCreateInfo& info)
{
    VkImageView view = VK_NULL_HANDLE;
    VK_CHECK(vkCreateImageView(context->device, &info, context->HostAllocCallbacks(), &view));
    return view;
}

void RenderGraphAllocFns::DefaultDestroyImage(const VulkanContext* context, VkImage image, VmaAllocation allocation)
{
    vmaDestroyImage(context->allocator, image, allocation);
}

void RenderGraphAllocFns::DefaultDestroyImageView(const VulkanContext* context, VkImageView view)
{
    vkDestroyImageView(context->device, view, context->HostAllocCallbacks());
}

RenderGraphAllocFns::BufferAlloc RenderGraphAllocFns::DefaultCreateBuffer(const VulkanContext* context, const VkBufferCreateInfo& bufferInfo, const VmaAllocationCreateInfo& vmaAllocInfo)
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo allocInfo;
    const VkBufferCreateInfo sharedInfo = context->ApplyBufferSharing(bufferInfo);
    VK_CHECK(vmaCreateBuffer(context->allocator, &sharedInfo, &vmaAllocInfo, &buffer, &alloc, &allocInfo));
    return {buffer, alloc, allocInfo.pMappedData};
}

RenderGraphAllocFns::BufferAlloc RenderGraphAllocFns::DefaultCreateBufferAligned(const VulkanContext* context, const VkBufferCreateInfo& bufferInfo, const VmaAllocationCreateInfo& vmaAllocInfo, VkDeviceSize minAlignment)
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo allocInfo;
    const VkBufferCreateInfo sharedInfo = context->ApplyBufferSharing(bufferInfo);
    VK_CHECK(vmaCreateBufferWithAlignment(context->allocator, &sharedInfo, &vmaAllocInfo, minAlignment, &buffer, &alloc, &allocInfo));
    return {buffer, alloc, allocInfo.pMappedData};
}

void RenderGraphAllocFns::DefaultDestroyBuffer(const VulkanContext* context, VkBuffer buffer, VmaAllocation allocation)
{
    vmaDestroyBuffer(context->allocator, buffer, allocation);
}

void RenderGraphAllocFns::DefaultDestroyAccelerationStructure(const VulkanContext* context, VkAccelerationStructureKHR accelerationStructure)
{
    vkDestroyAccelerationStructureKHR(context->device, accelerationStructure, context->HostAllocCallbacks());
}

VkDeviceAddress RenderGraphAllocFns::DefaultGetBufferDeviceAddress(const VulkanContext* context, VkBuffer buffer)
{
    VkBufferDeviceAddressInfo info = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer;
    return vkGetBufferDeviceAddress(context->device, &info);
}

void RenderGraphAllocFns::DefaultSetDebugName(const VulkanContext* context, VkObjectType type, uint64_t handle, const char* name)
{
#ifdef ENABLE_VULKAN_VALIDATION
    VkDebugUtilsObjectNameInfoEXT nameInfo{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    nameInfo.objectType = type;
    nameInfo.objectHandle = handle;
    nameInfo.pObjectName = name;
    vkSetDebugUtilsObjectNameEXT(context->device, &nameInfo);
#endif
}

void RenderGraphAllocFns::DefaultCmdPipelineBarrier2(VkCommandBuffer cmd, const VkDependencyInfo* dependencyInfo)
{
    vkCmdPipelineBarrier2(cmd, dependencyInfo);
}

void RenderGraphAllocFns::DefaultCmdClearColorImage(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, const VkClearColorValue* color, uint32_t rangeCount, const VkImageSubresourceRange* ranges)
{
    vkCmdClearColorImage(cmd, image, layout, color, rangeCount, ranges);
}

void RenderGraphAllocFns::DefaultCmdClearDepthStencilImage(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue* depthStencil, uint32_t rangeCount, const VkImageSubresourceRange* ranges)
{
    vkCmdClearDepthStencilImage(cmd, image, layout, depthStencil, rangeCount, ranges);
}

void RenderGraphAllocFns::DefaultCmdBeginDebugUtilsLabel(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT* label)
{
    vkCmdBeginDebugUtilsLabelEXT(cmd, label);
}

void RenderGraphAllocFns::DefaultCmdEndDebugUtilsLabel(VkCommandBuffer cmd)
{
    vkCmdEndDebugUtilsLabelEXT(cmd);
}

void RenderGraph::DestroyPhysicalResource(PhysicalResource& resource)
{
    if (resource.bIsImported) {
        return;
    }

    if (resource.dimensions.IsImage()) {
        for (uint32_t mip = 0; mip < resource.dimensions.levels; ++mip) {
            if (resource.mipViews[mip] != VK_NULL_HANDLE) {
                allocFns.destroyImageView(context, resource.mipViews[mip]);
                resource.mipViews[mip] = VK_NULL_HANDLE;
            }
            if (resource.storageMipDescriptorHandles[mip].IsValid() && resource.dimensions.Is3D()) {
                transientStorage3DFloat4HandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                resource.storageMipDescriptorHandles[mip] = {};
            }
            if (resource.storageMipDescriptorHandles[mip].IsValid()) {
                ImageChannelType storageType = GetImageChannelType(resource.dimensions.format, resource.aspect);
                switch (storageType) {
                    case ImageChannelType::Float4:
                        transientStorageFloat4HandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                        break;
                    case ImageChannelType::Float2:
                        transientStorageFloat2HandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                        break;
                    case ImageChannelType::Float:
                        transientStorageFloatHandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                        break;
                    case ImageChannelType::UInt4:
                        transientStorageUInt4HandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                        break;
                    case ImageChannelType::UInt2:
                        transientStorageUInt2HandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                        break;
                    case ImageChannelType::UInt:
                        transientStorageUIntHandleAllocator.Remove(resource.storageMipDescriptorHandles[mip]);
                        break;
                }
                resource.storageMipDescriptorHandles[mip] = {};
            }
        }

        if (resource.imageView != VK_NULL_HANDLE) {
            allocFns.destroyImageView(context, resource.imageView);
            resource.imageView = VK_NULL_HANDLE;
        }
        if (resource.sampledDescriptorHandle.IsValid() && resource.dimensions.Is3D()) {
            transientSampled3DFloat4HandleAllocator.Remove(resource.sampledDescriptorHandle);
            resource.sampledDescriptorHandle = {};
        }
        if (resource.sampledDescriptorHandle.IsValid()) {
            ImageChannelType sampledChannelType = GetImageChannelType(resource.dimensions.format, resource.aspect);
            switch (sampledChannelType) {
                case ImageChannelType::Float4:
                    transientSampledImageHandleAllocator.Remove(resource.sampledDescriptorHandle);
                    break;
                case ImageChannelType::Float2:
                    transientSampledFloat2HandleAllocator.Remove(resource.sampledDescriptorHandle);
                    break;
                case ImageChannelType::Float:
                    transientSampledFloatHandleAllocator.Remove(resource.sampledDescriptorHandle);
                    break;
                case ImageChannelType::UInt4:
                    transientSampledUInt4HandleAllocator.Remove(resource.sampledDescriptorHandle);
                    break;
                case ImageChannelType::UInt2:
                    transientSampledUInt2HandleAllocator.Remove(resource.sampledDescriptorHandle);
                    break;
                case ImageChannelType::UInt:
                    transientSampledUIntHandleAllocator.Remove(resource.sampledDescriptorHandle);
                    break;
            }
            resource.sampledDescriptorHandle = {};
        }

        if (resource.depthOnlyView != VK_NULL_HANDLE) {
            allocFns.destroyImageView(context, resource.depthOnlyView);
            resource.depthOnlyView = VK_NULL_HANDLE;
        }
        if (resource.depthOnlyDescriptorHandle.IsValid()) {
            transientSampledFloatHandleAllocator.Remove(resource.depthOnlyDescriptorHandle);
            resource.depthOnlyDescriptorHandle = {};
        }

        if (resource.stencilOnlyView != VK_NULL_HANDLE) {
            allocFns.destroyImageView(context, resource.stencilOnlyView);
            resource.stencilOnlyView = VK_NULL_HANDLE;
        }
        if (resource.stencilOnlyDescriptorHandle.IsValid()) {
            transientSampledUIntHandleAllocator.Remove(resource.stencilOnlyDescriptorHandle);
            resource.stencilOnlyDescriptorHandle = {};
        }

        if (resource.image != VK_NULL_HANDLE) {
            allocFns.destroyImage(context, resource.image, resource.imageAllocation);
            resource.image = VK_NULL_HANDLE;
            resource.imageAllocation = VK_NULL_HANDLE;
        }
    }
    else {
        if (resource.accelerationStructure != VK_NULL_HANDLE) {
            allocFns.destroyAccelerationStructure(context, resource.accelerationStructure);
            resource.accelerationStructure = VK_NULL_HANDLE;
        }
        if (resource.asDescriptorHandle.IsValid()) {
            transientASHandleAllocator.Remove(resource.asDescriptorHandle);
            resource.asDescriptorHandle = {};
        }
        if (resource.buffer != VK_NULL_HANDLE) {
            allocFns.destroyBuffer(context, resource.buffer, resource.bufferAllocation);
            resource.buffer = VK_NULL_HANDLE;
            resource.bufferAllocation = VK_NULL_HANDLE;
        }
    }

    resource.descriptorWritten = false;
    resource.addressRetrieved = false;
    resource.event = {};
}

void RenderGraph::CreatePhysicalImage(PhysicalResource& resource, const ResourceDimensions& dim)
{
    auto debugName = Core::InlineString<>("PhysicalImage");
    debugName.Append(debugNameCounter++);
    resource.debugName = debugName;
    VkImageCreateInfo imageInfo = VkHelpers::ImageCreateInfo(dim.format, {dim.width, dim.height, dim.depth}, dim.imageUsage);
    imageInfo.mipLevels = dim.levels;
    imageInfo.arrayLayers = dim.layers;
    imageInfo.samples = static_cast<VkSampleCountFlagBits>(dim.samples);
    if (dim.Is3D()) {
        ENGINE_ASSERT(Renderer, GetImageChannelType(dim.format, VK_IMAGE_ASPECT_COLOR_BIT) == ImageChannelType::Float4, "[RDG] 3D texture '{}' must use an RGBA float format", dim.resourceId.ToString());
        imageInfo.imageType = VK_IMAGE_TYPE_3D;
    }
    if (dim.bConcurrent) {
        imageInfo = context->ApplyImageSharing(imageInfo, false);
    }

    auto imageAlloc = allocFns.createImage(context, imageInfo);
    resource.image = imageAlloc.image;
    resource.imageAllocation = imageAlloc.allocation;

    allocFns.setDebugName(context, VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(resource.image), resource.debugName.c_str());

    VkImageAspectFlags aspectFlags = VK_IMAGE_ASPECT_COLOR_BIT;
    if (dim.format == VK_FORMAT_D16_UNORM || dim.format == VK_FORMAT_D32_SFLOAT || dim.format == VK_FORMAT_X8_D24_UNORM_PACK32) {
        aspectFlags = VK_IMAGE_ASPECT_DEPTH_BIT;
    }
    else if (dim.format == VK_FORMAT_D16_UNORM_S8_UINT || dim.format == VK_FORMAT_D24_UNORM_S8_UINT || dim.format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
        aspectFlags = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    else if (dim.format == VK_FORMAT_S8_UINT) {
        aspectFlags = VK_IMAGE_ASPECT_STENCIL_BIT;
    }

    resource.aspect = aspectFlags;
    resource.dimensions = dim;
    resource.event = {};

    constexpr VkImageUsageFlags TRANSFER_ONLY = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if ((dim.imageUsage & ~TRANSFER_ONLY) == 0) {
        return;
    }

    VkImageViewCreateInfo viewInfo = VkHelpers::ImageViewCreateInfo(resource.image, dim.format, aspectFlags);
    if (dim.Is3D()) {
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_3D;
    }

    VkImageViewCreateInfo sampledViewInfo = viewInfo;
    sampledViewInfo.subresourceRange.levelCount = dim.levels;
    resource.imageView = allocFns.createImageView(context, sampledViewInfo);

    if ((aspectFlags & VK_IMAGE_ASPECT_DEPTH_BIT) && (aspectFlags & VK_IMAGE_ASPECT_STENCIL_BIT)) {
        VkImageViewCreateInfo depthViewInfo = viewInfo;
        depthViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        depthViewInfo.subresourceRange.levelCount = dim.levels;
        resource.depthOnlyView = allocFns.createImageView(context, depthViewInfo);

        VkImageViewCreateInfo stencilViewInfo = viewInfo;
        stencilViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        stencilViewInfo.subresourceRange.levelCount = dim.levels;
        resource.stencilOnlyView = allocFns.createImageView(context, stencilViewInfo);
    }

    for (uint32_t mip = 0; mip < dim.levels; ++mip) {
        VkImageViewCreateInfo mipViewInfo = viewInfo;
        mipViewInfo.subresourceRange.baseMipLevel = mip;
        mipViewInfo.subresourceRange.levelCount = 1;

        // For depth+stencil, mipViews are depth-only (stencil mips not supported)
        if ((aspectFlags & VK_IMAGE_ASPECT_DEPTH_BIT) && (aspectFlags & VK_IMAGE_ASPECT_STENCIL_BIT)) {
            mipViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        }

        resource.mipViews[mip] = allocFns.createImageView(context, mipViewInfo);
    }
}

void RenderGraph::CreatePhysicalBuffer(PhysicalResource& resource, const ResourceDimensions& dim)
{
    auto debugName = Core::InlineString<>("PhysicalBuffer");
    debugName.Append(debugNameCounter++);
    resource.debugName = debugName;
    VkBufferCreateInfo bufferInfo = {};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = dim.bufferSize;
    bufferInfo.usage = dim.bufferUsage;

    VmaAllocationCreateInfo vmaAllocInfo = {};
    vmaAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    const auto bufAlloc = dim.bufferMinAlignment > 0
                              ? allocFns.createBufferAligned(context, bufferInfo, vmaAllocInfo, dim.bufferMinAlignment)
                              : allocFns.createBuffer(context, bufferInfo, vmaAllocInfo);
    resource.buffer = bufAlloc.buffer;
    resource.bufferAllocation = bufAlloc.allocation;

    allocFns.setDebugName(context, VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(resource.buffer), resource.debugName.c_str());

    resource.dimensions = dim;
    resource.event = {};

    if (dim.IsAccelerationStructure()) {
        VkAccelerationStructureCreateInfoKHR createInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        createInfo.buffer = resource.buffer;
        createInfo.offset = 0;
        createInfo.size = dim.bufferSize;
        createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        VK_CHECK(vkCreateAccelerationStructureKHR(context->device, &createInfo, context->HostAllocCallbacks(), &resource.accelerationStructure));

        resource.asDescriptorHandle = transientASHandleAllocator.Add();
        ENGINE_ASSERT(Renderer, resource.asDescriptorHandle.IsValid(), "Acceleration-structure descriptor pool exhausted (RDG_MAX_TLAS)");

        VkAccelerationStructureDeviceAddressInfoKHR addrInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addrInfo.accelerationStructure = resource.accelerationStructure;
        const VkDeviceAddress asAddress = vkGetAccelerationStructureDeviceAddressKHR(context->device, &addrInfo);
        resourceManager->bindlessRDGRTDescriptorBuffer.WriteAccelerationStructureDescriptor(resource.asDescriptorHandle.index, asAddress);
    }
}

VRAMReport RenderGraph::GenerateVramReport() const
{
    VRAMReport report;

    // Logical VRAM (no aliasing)
    // Sum declared sizes per category. Resources with multiple category bits are counted in each.
    auto AddLogicalBytes = [&](RenderCategory cat, VkDeviceSize bytes) {
        const auto mask = static_cast<uint64_t>(cat);
        for (uint32_t bit = 0; bit < RENDER_CATEGORY_BIT_COUNT; ++bit) {
            if (mask & (1ull << bit)) {
                report.logical[bit] += bytes;
            }
        }
    };

    for (const auto& tex : textures) {
        if (tex.accumulatedUsage == 0) { continue; }
        const VkDeviceSize rowBytes = static_cast<VkDeviceSize>(tex.textureInfo.width) * tex.textureInfo.height * tex.textureInfo.depth * 4;
        AddLogicalBytes(tex.category, rowBytes);
        report.logicalTotal += rowBytes;
    }
    for (const auto& buf : buffers) {
        if (buf.accumulatedUsage == 0) { continue; }
        AddLogicalBytes(buf.category, buf.bufferInfo.size);
        report.logicalTotal += buf.bufferInfo.size;
    }

    // Physical VRAM Usage (w/ aliasing)
    for (const auto& phys : physicalResources) {
        if (!phys.IsAllocated()) { continue; }

        VkDeviceSize size = 0;
        if (phys.dimensions.IsImage() && phys.imageAllocation != VK_NULL_HANDLE) {
            VmaAllocationInfo info{};
            vmaGetAllocationInfo(context->allocator, phys.imageAllocation, &info);
            size = info.size;
        }
        else if (phys.dimensions.IsBuffer() && phys.bufferAllocation != VK_NULL_HANDLE) {
            VmaAllocationInfo info{};
            vmaGetAllocationInfo(context->allocator, phys.bufferAllocation, &info);
            size = info.size;
        }

        if (size == 0) { continue; }
        report.physicalTotal += size;

        const auto mask = static_cast<uint64_t>(phys.category);
        const auto popCount = static_cast<uint32_t>(std::popcount(mask));

        if (popCount == 1) {
            for (uint32_t bit = 0; bit < RENDER_CATEGORY_BIT_COUNT; ++bit) {
                if (mask & (1ull << bit)) {
                    report.physicalExclusive[bit] += size;
                    break;
                }
            }
        }
        else if (popCount > 1) {
            report.physicalSharedPoolBytes += size;
            report.sharedPoolCategories |= phys.category;
        }
    }

    for (uint32_t bit = 0; bit < RENDER_CATEGORY_BIT_COUNT; ++bit) {
        const auto group = static_cast<uint32_t>(RENDER_CATEGORY_GROUP_OF[bit]);
        report.logicalGroup[group] += report.logical[bit];
        report.physicalExclusiveGroup[group] += report.physicalExclusive[bit];
    }

    return report;
}

void RenderGraph::AppendUsageChain(PhysicalResource& phys, StringID resourceId, bool bCanAlias, bool debugLogging)
{
#ifdef WDEBUG
    if (!debugLogging) return;

    const char* name = resourceId.ToString();
    const char* nameStr = name ? name : "<unresolved>";

    if (!phys.usageChain.IsEmpty()) { phys.usageChain.Append(" -> "); }
    if (!bCanAlias) { phys.usageChain.Append("[noalias]"); }
    phys.usageChain.Append(nameStr);
#endif
}
} // Render
