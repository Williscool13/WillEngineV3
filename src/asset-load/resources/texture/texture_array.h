//
// Created by William on 2026-10-08.
//

#ifndef WILL_ENGINE_TEXTURE_ARRAY_H
#define WILL_ENGINE_TEXTURE_ARRAY_H

#include "core/containers/inline_path.h"
#include "core/containers/inline_string.h"
#include "asset-load/asset_manager_types.h"
#include "utils/compression/compression.h"
#include "asset-load/ids/texture_array_id.h"
#include "render/descriptors/vk_bindless_resources_sampler_images.h"

namespace Engine
{
struct TextureArray
{
    enum class LoadState
    {
        NotLoaded,
        Loading,
        Loaded,
        FailedToLoad
    };

    Core::Path source{};
    Core::InlineString<128> name{};
    TextureArrayID textureArrayId{};
    TextureArrayHandle selfHandle{TextureArrayHandle::INVALID};
    uint64_t dataOffset{0};
    uint64_t dataSize{0};
    uint64_t uncompressedSize{0};
    Utils::CompressionType compressionType{Utils::CompressionType::Zstd};
    LoadState loadState{LoadState::NotLoaded};
    Render::BindlessTextureArrayHandle bindlessHandle{};

    Render::AllocatedImage image;
    Render::ImageView imageView;
};
} // Engine

#endif //WILL_ENGINE_TEXTURE_ARRAY_H
