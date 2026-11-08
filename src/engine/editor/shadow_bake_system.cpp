//
// Created by William on 2026-10-09.
//

#include "shadow_bake_system.h"

#include <cstring>
#include <glm/glm.hpp>

#include "engine/engine_api.h"
#include "engine/asset_manager.h"
#include "engine/include/engine_context.h"
#include "utils/logging/log.h"
#include "engine/components/render/light_components.h"
#include "engine/editor/probe_bake_system.h"
#include "assets/resources/wimage_format.h"
#include "engine/systems/render_systems.h"
#include "core/containers/inline_string.h"
#include "platform/file_utils.h"
#include "platform/paths.h"
#include "render/render-view/local_shadow_views.h"

namespace Engine
{
ShadowBakeKey MakeShadowBakeKey(const LightInfo& light)
{
    const Render::LocalShadowBakeParams params = Render::GetLocalShadowBakeParams(light);
    ShadowBakeKey key{};
    for (int32_t i = 0; i < 3; ++i) {
        key.eye[i] = params.eye[i];
        key.forward[i] = params.forward[i];
    }
    key.tanHalf = params.tanHalf;
    key.nearPlane = params.nearPlane;
    key.farPlane = params.farPlane;
    key.faceCount = params.faceCount;
    return key;
}

bool IsShadowBakeCurrent(const ShadowBakeKey& baked, const LightInfo& light)
{
    constexpr float EPSILON = 1e-3f;
    const ShadowBakeKey live = MakeShadowBakeKey(light);
    bool bMatch = baked.faceCount == live.faceCount
                  && glm::abs(baked.tanHalf - live.tanHalf) <= EPSILON
                  && glm::abs(baked.nearPlane - live.nearPlane) <= EPSILON
                  && glm::abs(baked.farPlane - live.farPlane) <= EPSILON;
    for (int32_t i = 0; i < 3 && bMatch; ++i) {
        bMatch = glm::abs(baked.eye[i] - live.eye[i]) <= EPSILON && glm::abs(baked.forward[i] - live.forward[i]) <= EPSILON;
    }
    return bMatch;
}

#if WILL_EDITOR

static bool LightForBake(EngineState* state, entt::entity entity, uint64_t& outShadowId, uint32_t& outResolution, LightInfo& outLight, Engine::SystemRegistry& registry)
{
    if (!registry.Valid(entity)) { return false; }

    uint32_t slot = AnalyticLightStore::INVALID_SLOT;
    if (const auto* area = registry.TryGet<Component::AreaLightComponent>(entity); area && area->shadowMode == Component::LightShadowMode::Baked) {
        slot = Component::FindLightSlot(registry, entity);
        outShadowId = area->shadowId;
        outResolution = Component::ShadowBakeResolutionPixels(area->shadowBakeResolution);
    }
    else if (const auto* sphere = registry.TryGet<Component::SphereLightComponent>(entity); sphere && sphere->shadowMode == Component::LightShadowMode::Baked) {
        slot = Component::FindLightSlot(registry, entity);
        outShadowId = sphere->shadowId;
        outResolution = Component::ShadowBakeResolutionPixels(sphere->shadowBakeResolution);
    }
    if (slot == AnalyticLightStore::INVALID_SLOT || outShadowId == 0) { return false; }

    outLight = registry.Service<Engine::AnalyticLightStore>().Lights()[slot];
    return outLight.range > 0.0f;
}

static void WriteShadowMap(EngineContext* ctx, EngineState* state, Engine::SystemRegistry& registry, uint64_t shadowId, uint32_t resolution, const ShadowBakeKey& key, const Core::HeapArray<uint16_t>& pixels)
{
    const Assets::WImageDesc desc{VK_FORMAT_R16_UNORM, resolution, resolution, 1, key.faceCount};
    const size_t blobSize = Assets::WImageBlobSize(desc);
    auto blob = Core::HeapArray<uint8_t>(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::EngineContext, blobSize);
    Assets::WImageBlobInit(blob.Data(), blob.Size(), desc);
    const size_t faceBytes = static_cast<size_t>(resolution) * resolution * sizeof(uint16_t);
    for (uint32_t face = 0; face < key.faceCount; ++face) {
        memcpy(Assets::WImageFaceData(blob.Data(), 0, face), reinterpret_cast<const uint8_t*>(pixels.Data()) + face * faceBytes, faceBytes);
    }

    auto compressed = Core::HeapArray<uint8_t>(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::EngineContext, Utils::CompressMaxSize(Utils::CompressionType::Zstd, blobSize));
    const size_t compressedSize = Utils::Compress(Utils::CompressionType::Zstd, blob.Data(), blobSize, compressed.Data(), compressed.Size());

    const IAssetLoader::ShadowMapInfo* previous = registry.Assets().GetShadowMapInfo(shadowId);
    WShadowMapHeader header{};
    header.shadowId = shadowId;
    header.contentVersion = previous ? previous->contentVersion + 1 : 1;
    header.resolution = resolution;
    header.key = key;
    header.dataSize = compressedSize;
    header.uncompressedSize = blobSize;

    const Core::Path directory = Platform::GetAssetPath() / "shadows";
    Platform::CreateDirectories(directory);
    const Core::InlineString<64> fileName = Core::InlineString<64>::Format("shadow_%llu.wshadowmap", static_cast<unsigned long long>(shadowId));
    const Core::Path path = directory / fileName.c_str();

    Core::Vector<std::byte> headerOut(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::EngineContext);
    WriteWShadowMapHeader(headerOut, header);
    if (!Platform::WriteFile(path, headerOut.Data(), headerOut.Size()) || !Platform::AppendFile(path, compressed.Data(), compressedSize)) {
        Engine::Toast(ctx, Engine::ToastLevel::Error, Core::InlineString<256>::Format("Shadow bake failed to write %s", path.c_str()).c_str(), 0.0f);
        return;
    }
    ctx->rescan.bResources = true;
    Engine::Toast(ctx, Engine::ToastLevel::Info, Core::InlineString<256>::Format("Baked shadow map %s", path.c_str()).c_str(), 3.0f);
}

void ShadowBakeSystem::Enqueue(entt::entity light)
{
    if (light == entity || queue.Contains(light) || queue.IsFull()) { return; }
    if (!IsBusy()) {
        batchTotal = 0;
        batchDone = 0;
    }
    queue.PushBack(light);
    ++batchTotal;
}

void ShadowBakeSystem::EnqueueAll(Engine::SystemRegistry& registry)
{
    for (const auto [light, comp] : registry.View<Component::AreaLightComponent>().each()) {
        if (comp.shadowMode == Component::LightShadowMode::Baked) { Enqueue(light); }
    }
    for (const auto [light, comp] : registry.View<Component::SphereLightComponent>().each()) {
        if (comp.shadowMode == Component::LightShadowMode::Baked) { Enqueue(light); }
    }
}

void ShadowBakeSystem::Cancel()
{
    queue.Clear();
    requestId = 0;
    entity = entt::null;
    pixels = {};
}

void ShadowBakeSystem::Tick(EngineContext* ctx, EngineState* state, Engine::SystemRegistry& registry)
{
    Render::FrameBuffer& frameBuffer = registry.FrameMut<Render::FrameBuffer>();
    frameBuffer.shadowBake = {};
    ShadowBakeCaptureStaging& capture = ctx->shadowBakeCapture;

    if (capture.bReady.load(std::memory_order_acquire)) {
        if (requestId != 0 && capture.requestId == requestId && capture.resolution == resolution) {
            const size_t faceTexels = static_cast<size_t>(resolution) * resolution;
            memcpy(pixels.Data() + face * faceTexels, capture.pixels.Data(), faceTexels * sizeof(uint16_t));
            ++face;
            if (face == key.faceCount) {
                WriteShadowMap(ctx, state, registry, shadowId, resolution, key, pixels);
                ++batchDone;
                requestId = 0;
                entity = entt::null;
                pixels = {};
            }
            else {
                requestId = nextRequestId++;
            }
        }
        capture.pixels = {};
        capture.bReady.store(false, std::memory_order_release);
    }

    while (requestId == 0 && !queue.IsEmpty() && !ProbeBakeInFlight(state)) {
        const entt::entity next = queue.PopBackValue();
        if (!LightForBake(state, next, shadowId, resolution, light, registry)) {
            ++batchDone;
            continue;
        }
        entity = next;
        key = MakeShadowBakeKey(light);
        face = 0;
        pixels = Core::HeapArray<uint16_t>(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::EngineContext, static_cast<size_t>(resolution) * resolution * key.faceCount);
        // Physics bodies may have changed since the flags were last evaluated
        EvaluateAllInstanceRenderStates(state, registry);
        requestId = nextRequestId++;
    }

    if (requestId != 0) {
        frameBuffer.shadowBake = {
            .requestId = requestId,
            .light = light,
            .face = face,
            .resolution = resolution,
            .slopeBias = state->lighting.localShadows.slopeBias,
        };
    }
}

void ShadowBakeTick(EngineContext* ctx, EngineState* state, Engine::SystemRegistry& registry)
{
    state->shadowBake.Tick(ctx, state, registry);
}

#else

void ShadowBakeSystem::Enqueue(entt::entity) {}
void ShadowBakeSystem::EnqueueAll(Engine::SystemRegistry&) {}
void ShadowBakeSystem::Cancel() {}
void ShadowBakeSystem::Tick(EngineContext*, EngineState*, Engine::SystemRegistry&) {}
void ShadowBakeTick(EngineContext*, EngineState*, Engine::SystemRegistry&) {}

#endif
} // Engine
