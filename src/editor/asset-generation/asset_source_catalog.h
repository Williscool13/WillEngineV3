//
// Created by William on 2026-07-30.
//

#pragma once

#include <cstdint>

#include "core/containers/inline_path.h"
#include "core/containers/inline_vector.h"

namespace Core
{
class MemoryManager;
}

namespace Editor
{
enum class AssetSourceKind : uint8_t
{
    Model,
    Texture,
    EnvironmentMap,
    Font,
};

enum class AssetOutputState : uint8_t
{
    Missing,
    Outdated,
    DerivativeContentOutdated,
    OutdatedAndDerivativeContent,
    Current,
};

struct AssetSourceEntry
{
    AssetSourceKind kind{};
    AssetOutputState state{};
    uint8_t externalIndex{};
    // A model source with a skin generates a .wskmesh
    bool bSkinned{};
    Core::Path sourcePath{};
    // Different from the [texturename].wtexture the generator automatically creates it as
    Core::Path outputOverride{};
};

/**
 * Generatable sources found by scanning assets/ (.gltf/.glb, standalone .jpg/.png, .hdr, .ttf). Images in or under a directory containing a model source are excluded.
 */
struct AssetSourceCatalog
{
    Core::InlineVector<AssetSourceEntry, 1024> entries;
    uint32_t outdatedCount{0};
    uint32_t staleModelTextureCount{0};

    void Scan(Core::MemoryManager& memoryManager);
    /** path is absolute or relative to the asset root; case and slash direction are ignored. */
    [[nodiscard]] const AssetSourceEntry* Find(std::string_view path) const;
    static const char* KindName(AssetSourceKind kind);
    static Core::Path OutputPathFor(const AssetSourceEntry& entry);
    static Core::Path TextureOutputDirFor(const AssetSourceEntry& entry);
};
} // Editor
