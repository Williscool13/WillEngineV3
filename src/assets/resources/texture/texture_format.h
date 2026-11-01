//
// Created by William on 2026-03-09.
//

#ifndef WILL_ENGINE_TEXTURE_FORMAT_H
#define WILL_ENGINE_TEXTURE_FORMAT_H

#include <cstdint>
#include <optional>

#include "core/containers/inline_path.h"
#include "core/containers/vector.h"
#include "utils/compression/compression.h"

namespace Assets
{
constexpr uint32_t TEXTURE_MAJOR_VERSION = 1;
constexpr uint32_t TEXTURE_MINOR_VERSION = 1;
constexpr size_t WTEXTURE_NAME_LENGTH = 128;
constexpr size_t WTEXTURE_GEN_SOURCE_LENGTH = 256;

constexpr Utils::CompressionType DEFAULT_TEXTURE_COMPRESSION = Utils::CompressionType::Zstd;

enum class TextureCategory : uint32_t
{
    Standalone = 0,
    Model = 1,
    Builtin = 2,
    Procedural = 3,
};

/**
 * bUngenerated marks a script-declared stub: header only with no body, carrying its generation recipe.
 */
struct WTextureHeader
{
    uint64_t textureId{0};
    char name[WTEXTURE_NAME_LENGTH]{};

    uint32_t major{TEXTURE_MAJOR_VERSION};
    uint32_t minor{TEXTURE_MINOR_VERSION};

    uint64_t contentVersion{0};

    uint32_t width{0};
    uint32_t height{0};
    uint32_t mipCount{0};
    uint64_t dataOffset{0};
    uint64_t dataSize{0};
    uint64_t uncompressedSize{0};
    Utils::CompressionType compressionType{DEFAULT_TEXTURE_COMPRESSION};

    bool bUngenerated{false};
    char genSource[WTEXTURE_GEN_SOURCE_LENGTH]{};
    uint32_t genFormat{0};
    bool bGenMips{true};
    bool bGenFlipY{false};

    TextureCategory category{TextureCategory::Standalone};

    /** Model-owned textures only */
    uint64_t ownerModelId{0};
    uint32_t ownerImageIndex{UINT32_MAX};
};

bool WriteWTextureHeader(Core::Vector<std::byte>& out, const WTextureHeader& header);
std::optional<WTextureHeader> ReadWTextureHeader(const void* data, uint64_t size);
std::optional<WTextureHeader> ReadWTextureHeader(const Core::Path& path);
std::optional<WTextureHeader> ReadWTextureHeaderAnyVersion(const Core::Path& path);
} // Assets

#endif //WILL_ENGINE_TEXTURE_FORMAT_H
