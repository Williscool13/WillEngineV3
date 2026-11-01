//
// Created by William on 2026-08-01.
//

#ifndef WILL_ENGINE_EDITOR_TEXTURE_RESIDENCY_H
#define WILL_ENGINE_EDITOR_TEXTURE_RESIDENCY_H

#include <cstdint>

#include "core/containers/map.h"
#include "core/containers/vector.h"

namespace Assets
{
struct Sampler;
struct Texture;
struct TextureID;
}

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;

/** Deferred-release residency for editor-previewed textures; ImGui samples them for frames after the last use. */
struct EditorTextureResidency
{
    struct Entry
    {
        Assets::Texture* texture{nullptr};
        uint64_t descSet{0};
        uint64_t freeOnFrame{~0x0ULL};
    };

    Assets::Sampler* sampler{nullptr};
    Core::Map<Assets::TextureID, Entry> entries{};
    Core::Vector<Entry> pendingRemoval{};

    EditorTextureResidency() = default;
    explicit EditorTextureResidency(Core::TlsfAllocator* allocator);
    ~EditorTextureResidency() = default;

    void Tick(EngineContext* ctx, EngineState* state, SystemRegistry& registry);
    void Acquire(EngineContext* ctx, EngineState* state, SystemRegistry& registry, Assets::TextureID id);
    uint64_t GetDescSet(Assets::TextureID id, EngineContext* ctx);
    void Release(Assets::TextureID id, EngineContext* ctx);
    void ReleaseAll(EngineContext* ctx);
};
} // Engine

#endif //WILL_ENGINE_EDITOR_TEXTURE_RESIDENCY_H
