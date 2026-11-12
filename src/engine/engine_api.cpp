//
// Created by William on 2025-12-14.
//

#include "engine_api.h"

#include "asset_manager.h"
#include "engine/include/engine_context.h"
#include "assets/resources/texture/texture.h"

namespace Engine
{
EditorTextureResidency::EditorTextureResidency(Core::TlsfAllocator* allocator)
    : entries(allocator, Core::AllocTag::EngineContext, 256),
      pendingRemoval(allocator, Core::AllocTag::EngineContext, 256)
{}

void EditorTextureResidency::Tick(EngineContext* ctx, EngineState* state, SystemRegistry& registry)
{
    for (auto it = pendingRemoval.begin(); it != pendingRemoval.end();) {
        if (ctx->currentRenderFrame >= it->freeOnFrame) {
            ctx->removeImguiTextureFn(it->descSet);
            registry.Assets().UnloadTexture(it->texture->textureId);
            it = pendingRemoval.Remove(it);
        }
        else {
            ++it;
        }
    }
}

void EditorTextureResidency::Acquire(EngineContext* ctx, EngineState* state, SystemRegistry& registry, Assets::TextureID id)
{
    if (entries.Contains(id)) { return; }

    // Recover from destruction queue if re-acquired before cleanup
    for (auto it = pendingRemoval.begin(); it != pendingRemoval.end(); ++it) {
        if (it->texture && it->texture->textureId == id) {
            entries[id] = *it;
            pendingRemoval.Remove(it);
            return;
        }
    }

    if (!sampler) {
        Assets::SamplerDesc desc{};
        desc.minFilter = VK_FILTER_NEAREST;
        desc.magFilter = VK_FILTER_NEAREST;
        sampler = registry.Assets().LoadSampler(desc);
    }

    entries[id].texture = registry.Assets().LoadTexture(id);
}

uint64_t EditorTextureResidency::GetDescSet(Assets::TextureID id, EngineContext* ctx)
{
    if (sampler->loadState != Assets::Sampler::LoadState::Loaded) { return 0; }

    auto it = entries.Find(id);
    if (!it) { return 0; }
    Entry& e = *it;
    if (e.texture && e.texture->loadState == Assets::Texture::LoadState::Loaded && !e.descSet) {
        e.descSet = ctx->addImguiTextureFn(
            reinterpret_cast<uint64_t>(sampler->sampler.handle),
            reinterpret_cast<uint64_t>(e.texture->imageView.handle));
    }
    return e.descSet;
}

void EditorTextureResidency::Release(Assets::TextureID id, EngineContext* ctx)
{
    auto it = entries.Find(id);
    if (!it) { return; }
    Entry& e = *it;
    e.freeOnFrame = ctx->currentRenderFrame + Render::FRAME_BUFFER_COUNT * 2;
    pendingRemoval.PushBack(e);
    entries.Remove(id);
}

void EditorTextureResidency::ReleaseAll(EngineContext* ctx)
{
    for (const auto& [id, e] : entries) {
        e.freeOnFrame = ctx->currentRenderFrame + Render::FRAME_BUFFER_COUNT * 2;
        pendingRemoval.PushBack(e);
    }
    entries.Clear();
}

ComponentRegistry::ComponentRegistry(Core::TlsfAllocator* allocator)
{
    registry = Core::Vector<ComponentEntry>(allocator, Core::AllocTag::EngineState, 1024);
    registryMapping = Core::Map<StringID, size_t>(allocator, Core::AllocTag::EngineState, 1024);
    runtimeState = Core::Vector<RuntimeStateEntry>(allocator, Core::AllocTag::EngineState, 128);
    runtimeStateMapping = Core::Map<StringID, size_t>(allocator, Core::AllocTag::EngineState, 128);
}

EditorState::EditorState(Core::TlsfAllocator* allocator)
    : openAssets(allocator, Core::AllocTag::EngineState, 32),
      selectedEntities(allocator, Core::AllocTag::EngineState, 64),
      prevSelectedEntities(allocator, Core::AllocTag::EngineState, 64),
      undo(allocator),
      selectedFolders(allocator, Core::AllocTag::EngineState, 64),
      texResidency(allocator)
{}

InputState::InputState(Core::TlsfAllocator* allocator)
    : bindings(allocator, Core::AllocTag::EngineState, 128),
      defaultBindings(allocator, Core::AllocTag::EngineState, 128),
      actionIndex(allocator, Core::AllocTag::EngineState, 128),
      actionStates(allocator, Core::AllocTag::EngineState, 128)
{}

EngineState::EngineState(Core::TlsfAllocator* allocator, Core::VirtualMemoryManager* virtualMemory)
    : allocator(allocator),
      commandQueue(allocator),
      stableIdToEntityMap(allocator, Core::AllocTag::EngineState, 64),
      physicsDrivenTransforms(allocator, Core::AllocTag::EngineState),
      componentRegistry(allocator),
      mcpTools(allocator),
      input(allocator),
      editor(allocator)
{
    triLightStore.Init(MAX_LIGHTS - MAX_ANALYTIC_LIGHTS, allocator, Core::AllocTag::Render);
    instanceStore.Init(MAX_INSTANCE_SLOTS, allocator, virtualMemory, Core::AllocTag::RenderMesh);
    modelStore.Init(MAX_MODEL_SLOTS, allocator, virtualMemory, Core::AllocTag::RenderMesh);
    deformStore.Init(MAX_DEFORM_SLOTS, MAX_DEFORM_VERTICES, allocator, Core::AllocTag::RenderMesh);
    analyticLightStore.Init(MAX_ANALYTIC_LIGHTS, allocator, Core::AllocTag::Render);
    debug.emissive.entries = Core::Vector<EmissiveDebugEntry>(allocator, Core::AllocTag::EngineState);

    const uint64_t clayMemorySize = Clay_MinMemorySize();
    void* clayMemory = allocator->Alloc(clayMemorySize, Core::AllocTag::Clay);
    clayArena = Clay_CreateArenaWithCapacityAndMemory(clayMemorySize, clayMemory);
    Clay_Initialize(clayArena, {0.0f, 0.0f}, {nullptr, 0});
}
} // namespace Engine
