//
// Created by William on 2025-12-11.
//

#include "resource_manager.h"

#include "vulkan/vk_config.h"
#include "vulkan/vk_context.h"
#include "vulkan/vk_utils.h"

namespace Render
{
ResourceManager::ResourceManager() = default;

ResourceManager::~ResourceManager()
{
    if (pointSampler != VK_NULL_HANDLE) {
        vkDestroySampler(context->device, pointSampler, context->HostAllocCallbacks());
    }
    if (linearSampler != VK_NULL_HANDLE) {
        vkDestroySampler(context->device, linearSampler, context->HostAllocCallbacks());
    }
    if (depthCompareSampler != VK_NULL_HANDLE) {
        vkDestroySampler(context->device, depthCompareSampler, context->HostAllocCallbacks());
    }
};

ResourceManager::ResourceManager(VulkanContext* context)
    : context(context)
{
    VkBufferCreateInfo bufferInfo = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.pNext = nullptr;
    bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo vmaAllocInfo = {};
    vmaAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    bufferInfo.size = MEGA_VERTEX_ATTRIBUTE_BUFFER_SIZE;
    megaVertexAttributeBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaVertexAttributeBuffer.SetDebugName("Mega Vertex Attribute Buffer");
    bufferInfo.size = MEGA_MESHLET_VERTEX_BUFFER_SIZE;
    megaMeshletVerticesBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaMeshletVerticesBuffer.SetDebugName("Mega Meshlet Vertex Buffer");
    bufferInfo.size = MEGA_MESHLET_TRIANGLE_BUFFER_SIZE;
    megaMeshletTrianglesBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaMeshletTrianglesBuffer.SetDebugName("Mega Meshlet Triangle Buffer");
    bufferInfo.size = MEGA_MESHLET_BUFFER_SIZE;
    megaMeshletBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaMeshletBuffer.SetDebugName("Mega Meshlet Buffer");
    bufferInfo.size = MEGA_PRIMITIVE_BUFFER_SIZE;
    primitiveBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    primitiveBuffer.SetDebugName("Mega Primitive Buffer");
    bufferInfo.size = MEGA_FONT_CURVE_BUFFER_SIZE;
    megaFontCurveBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaFontCurveBuffer.SetDebugName("Mega Font Curve Buffer");
    bufferInfo.size = MEGA_SKIN_BUFFER_SIZE;
    megaSkinBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaSkinBuffer.SetDebugName("Mega Skin Buffer");
    bufferInfo.size = DEFORM_VERTEX_POOL_SIZE;
    bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT | VK_BUFFER_USAGE_2_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    deformVertexPool = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    deformVertexPool.SetDebugName("Deformed Vertex Pool");
    bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT;

    bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT | VK_BUFFER_USAGE_2_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_2_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    bufferInfo.size = MEGA_VERTEX_POSITION_BUFFER_SIZE;
    megaVertexPositionBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaVertexPositionBuffer.SetDebugName("Mega Vertex Position Buffer");

    bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT | VK_BUFFER_USAGE_2_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_2_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    bufferInfo.size = MEGA_INDEX_BUFFER_SIZE;
    megaIndexBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaIndexBuffer.SetDebugName("Mega Index Buffer");

    bufferInfo.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    bufferInfo.size = MEGA_BLAS_BUFFER_SIZE;
    megaBLASBuffer = AllocatedBuffer::CreateAllocatedBuffer(context, bufferInfo, vmaAllocInfo);
    megaBLASBuffer.SetDebugName("Mega BLAS Buffer");



    bindlessSamplerTextureDescriptorBuffer.Init(context);
    bindlessRDGRTDescriptorBuffer = BindlessRDGRTResourcesDescriptorBuffer<RDG_MAX_TLAS>(context);
    bindlessRDGTransientDescriptorBuffer = BindlessTransientRDGResourcesDescriptorBuffer<
        4,
        4,
        RDG_MAX_SAMPLED_TEXTURES,
        RDG_MAX_STORAGE_FLOAT4,
        RDG_MAX_STORAGE_FLOAT2,
        RDG_MAX_STORAGE_FLOAT,
        RDG_MAX_STORAGE_UINT4,
        RDG_MAX_STORAGE_UINT2,
        RDG_MAX_STORAGE_UINT,
        RDG_MAX_SAMPLED_FLOAT2,
        RDG_MAX_SAMPLED_FLOAT,
        RDG_MAX_SAMPLED_UINT4,
        RDG_MAX_SAMPLED_UINT2,
        RDG_MAX_SAMPLED_UINT,
        RDG_MAX_MULTISAMPLED_IMAGE,
        RDG_MAX_MULTISAMPLED_UINT_IMAGE,
        RDG_MAX_SAMPLED_3D_FLOAT4,
        RDG_MAX_STORAGE_3D_FLOAT4
    >(context);

#if WILL_EDITOR
    debugReadback.Init(context, 8 * 1024 * 1024);
#endif

    VkSamplerCreateInfo pointSamplerInfo = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0f,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0f,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_ALWAYS,
        .minLod = 0.0f,
        .maxLod = VK_LOD_CLAMP_NONE,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE
    };

    VK_CHECK(vkCreateSampler(context->device, &pointSamplerInfo, context->HostAllocCallbacks(), &pointSampler));
    bindlessRDGTransientDescriptorBuffer.WriteSamplerDescriptor(RDG_POINT_SAMPLER_INDEX, {pointSampler, nullptr, {}});

    VkSamplerCreateInfo linearSamplerInfo = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0f,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0f,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_ALWAYS,
        .minLod = 0.0f,
        .maxLod = VK_LOD_CLAMP_NONE,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE
    };

    VK_CHECK(vkCreateSampler(context->device, &linearSamplerInfo, context->HostAllocCallbacks(), &linearSampler));
    bindlessRDGTransientDescriptorBuffer.WriteSamplerDescriptor(RDG_LINEAR_SAMPLER_INDEX, {linearSampler, nullptr, {}});

    VkSamplerCreateInfo depthCompareSamplerInfo = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0f,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0f,
        .compareEnable = VK_TRUE,
        .compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL,
        .minLod = 0.0f,
        .maxLod = 0.0f,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE
    };

    VK_CHECK(vkCreateSampler(context->device, &depthCompareSamplerInfo, context->HostAllocCallbacks(), &depthCompareSampler));
    bindlessRDGTransientDescriptorBuffer.WriteCompareSamplerDescriptor(RDG_LINEAR_DEPTH_SAMPLER_INDEX, {depthCompareSampler, nullptr, {}});

    VkExtent3D extent{
        .width = 1,
        .height = 1,
        .depth = 1
    };

    VkFormat imageFormat = GBUFFER_STABLE_ID_FORMAT;
    VkImageCreateInfo imageCreateInfo = VkHelpers::ImageCreateInfo(
        imageFormat,
        extent,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
    );
    imageCreateInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    blackDummyRG32Image = AllocatedImage::CreateAllocatedImage(context, imageCreateInfo);

    VkImageViewCreateInfo viewInfo = VkHelpers::ImageViewCreateInfo(
        blackDummyRG32Image.handle,
        blackDummyRG32Image.format,
        VK_IMAGE_ASPECT_COLOR_BIT
    );

    blackDummyRG32ImageView = ImageView::CreateImageView(context, viewInfo);

    proceduralTextureGenerateResources = ProceduralTextureGenerateResources(context);
    proceduralTextureGenerateResources.SetSampler(linearSampler, 0);

#if WILL_EDITOR
    environmentMapGenerateResources = EnvironmentMapGenerateResources(context);
    brdfLutGenerateResources = Render::BindlessResourcesStorage<1>(context);
    smaaLookupGenerateResources = Render::BindlessResourcesStorage<1>(context);
    smaaSearchGenerateResources = Render::BindlessResourcesStorage<1>(context);
#endif
}
} // Render
