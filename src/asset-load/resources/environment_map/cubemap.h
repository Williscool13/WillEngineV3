//
// Created by William on 2026-02-09.
//

#ifndef WILL_ENGINE_CUBEMAP_H
#define WILL_ENGINE_CUBEMAP_H
#include "render/interface/render_interface.h"
#include "core/containers/inline_path.h"
#include "asset-load/resources/environment_map/environment_map_format.h"
#include "core/containers/inline_string.h"
#include "render/descriptors/vk_bindless_resources_sampler_images.h"
#include "asset-load/asset_manager_types.h"
#include "asset-load/ids/environment_map_id.h"

namespace Engine
{
/**
 * Designed to be an accessible asset for standalone cubemaps
 */
struct Cubemap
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
    EnvironmentMapID cubemapId{};
    CubemapHandle selfHandle{CubemapHandle::INVALID};
    uint64_t dataOffset{0};
    uint64_t dataSize{0};
    uint64_t uncompressedSize{0};
    Utils::CompressionType compressionType{DEFAULT_ENV_MAP_COMPRESSION};
    LoadState loadState{LoadState::NotLoaded};
    Render::BindlessCubemapHandle bindlessHandle{};

    Render::AllocatedImage image;
    Render::ImageView imageView;
};
} // Engine

#endif //WILL_ENGINE_CUBEMAP_H
