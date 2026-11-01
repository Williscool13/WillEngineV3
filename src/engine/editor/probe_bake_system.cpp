//
// Created by William on 2026-07-22.
//

#include "probe_bake_system.h"

#include <cstring>
#include <glm/gtc/constants.hpp>

#include "engine/systems/camera_system.h"
#include "ddgi_converge_boost.h"
#include "engine/systems/render_systems.h"
#include "engine/engine_api.h"
#include "engine/include/engine_context.h"
#include "engine/asset_manager.h"
#include "assets/ids/probe_id.h"
#include "utils/logging/log.h"
#include "platform/paths.h"
#include "platform/file_utils.h"
#include "core/containers/inline_string.h"
#include "core/containers/inline_path.h"
#include "engine/profiles/profile_library.h"
#include "engine/components/core_components.h"
#include "engine/components/render/reflection_probe_component.h"
#include "glm/gtc/packing.hpp"

namespace Engine
{
constexpr float kProbeBakeOverscan = 1.2f;

struct ProbeFaceOrientation
{
    glm::vec3 forward;
    glm::vec3 up;
};

// Vulkan cube layer order: +X, -X, +Y, -Y, +Z, -Z (Y-up, GLM).
// Y rows are swapped in this engine though
static const ProbeFaceOrientation kProbeFaceOrientations[6] = {
    {{ 1.0f,  0.0f,  0.0f}, { 0.0f, -1.0f,  0.0f}},
    {{-1.0f,  0.0f,  0.0f}, { 0.0f, -1.0f,  0.0f}},
    {{ 0.0f, -1.0f,  0.0f}, { 0.0f,  0.0f, -1.0f}},
    {{ 0.0f,  1.0f,  0.0f}, { 0.0f,  0.0f,  1.0f}},
    {{ 0.0f,  0.0f,  1.0f}, { 0.0f, -1.0f,  0.0f}},
    {{ 0.0f,  0.0f, -1.0f}, { 0.0f, -1.0f,  0.0f}},
};

ProbeBakeSystem& ProbeBakeGet(Engine::EngineState* state)
{
    return state->probeBake;
}

#if WILL_EDITOR

bool ProbeBakeActive(Engine::EngineState* state)
{
    return ProbeBakeGet(state).bBakeActive;
}

bool ProbeBakeInFlight(Engine::EngineState* state)
{
    return ProbeBakeGet(state).phase != ProbeBakeSystem::Phase::Idle;
}

void ProbeBakeTick(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    ProbeBakeGet(state).Tick(ctx, state, registry);
}

void ProbeBakeOverrideView(Engine::EngineState* state, Render::RenderView& mainView)
{
    const ProbeBakeSystem& bake = ProbeBakeGet(state);
    if (bake.bViewOverrideActive) {
        mainView.currentViewData = bake.overrideView;
        mainView.previousViewData = bake.overrideView;
    }
}

void ProbeBakeScrubFrame(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Render::FrameBuffer& frameBuffer = registry.FrameMut<Render::FrameBuffer>();
    if (!ProbeBakeActive(state)) { return; }

    Render::ViewFamily& viewFamily = registry.FrameMut<Render::ViewFamily>();
    viewFamily.debugDraws.debugLines.Clear();
    viewFamily.debugDraws.debugBoxes.Clear();
    viewFamily.debugDraws.debugSpheres.Clear();
    viewFamily.debugDraws.debugRects.Clear();
    viewFamily.debugDraws.debugArrows.Clear();
    viewFamily.debugDraws.debugCapsules.Clear();
    viewFamily.debugDraws.debugCylinders.Clear();

    frameBuffer.selectedStableId = 0;
    frameBuffer.debug.bEnableGPUDebug = false;
}

void ProbeBakeSystem::Start(Engine::EngineContext* ctx, Engine::EngineState* state, entt::entity probe)
{
    if (bBakeActive || state->shadowBake.IsBusy()) { return; }
    probeEntity = probe;
    currentFace = 0;
    settleCounter = 0;
    captureSize = 0;
    bakeCropSize = 0;
    bakeForcedExtent = 0;
    bFacesReady = false;
    bDryRun = false;
    bBakeActive = true;
    phase = Phase::Starting;
}

void ProbeBakeSystem::StartDryRun(Engine::EngineContext* ctx, Engine::EngineState* state, entt::entity probe)
{
    if (bBakeActive) { return; }
    Start(ctx, state, probe);
    bDryRun = bBakeActive;
}

void ProbeBakeSystem::EnqueueAllProbes(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    bakeQueue.Clear();
    for (const entt::entity entity : registry.View<Component::ReflectionProbeComponent>()) {
        if (bakeQueue.IsFull()) { break; }
        bakeQueue.PushBack(entity);
    }
    bakeBatchTotal = static_cast<uint32_t>(bakeQueue.Size());
}

void ProbeBakeSystem::EnqueueAllProbesInterbounce(Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (phase == Phase::AwaitAssembles) {
        state->inputContext = stashedBatchInputContext;
        phase = Phase::Idle;
    }
    EnqueueAllProbes(state, registry);
    interbounceBatch.Clear();
    for (const entt::entity entity : bakeQueue) {
        if (interbounceBatch.IsFull()) { break; }
        interbounceBatch.PushBack(entity);
    }
    awaitedAssembles.Clear();
    bInterbounceBatch = true;
    bakePass = 1;
}

void ProbeBakeSystem::EnqueueProbeInterbounce(Engine::EngineState* state, entt::entity probe)
{
    if (phase == Phase::AwaitAssembles) {
        state->inputContext = stashedBatchInputContext;
        phase = Phase::Idle;
    }
    bakeQueue.Clear();
    bakeQueue.PushBack(probe);
    bakeBatchTotal = 1u;
    interbounceBatch.Clear();
    interbounceBatch.PushBack(probe);
    awaitedAssembles.Clear();
    bInterbounceBatch = true;
    bakePass = 1;
}

void ProbeBakeSystem::Cancel(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    if (bBakeActive) {
        state->lighting.reflectionProbe = stashedProbeConfig;
        state->debug.bGIFreeze = stashedGIFreeze;
        if (bGroundTruthBake) {
            state->lighting.groundTruthMode = stashedGroundTruthMode;
            state->lighting.groundTruthSpp = stashedGroundTruthSpp;
            state->lighting.bResetGroundTruth = true;
            bGroundTruthBake = false;
        }
        ClearProbeBakeHideSet(ctx, state, registry);
        state->inputContext = stashedInputContext;
        if (bakeForcedExtent > 0) {
            state->projectConfig.resolutionScale = stashedResolutionScale;
            bPendingExtentRestore = true;
            bakeForcedExtent = 0;
        }
    } else if (phase == Phase::AwaitAssembles) {
        state->inputContext = stashedBatchInputContext;
    }
    bakeQueue.Clear();
    bakeBatchTotal = 0;
    bInterbounceBatch = false;
    interbounceBatch.Clear();
    awaitedAssembles.Clear();
    bakePass = 1;
    bViewOverrideActive = false;
    bBakeActive = false;
    bDryRun = false;
    phase = Phase::Idle;
}

void ProbeBakeSystem::Tick(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry)
{
    Render::FrameBuffer& frameBuffer = registry.FrameMut<Render::FrameBuffer>();
    frameBuffer.bCaptureProbeFace = false;
    frameBuffer.probeCaptureCropSize = bBakeActive ? bakeCropSize : 0;

    if (bPendingExtentRestore) {
        frameBuffer.viewportResizeCommand = {true, stashedViewportOffsetX, stashedViewportOffsetY, stashedViewportWidth, stashedViewportHeight};
        bPendingExtentRestore = false;
    }

    // A mid-bake panel drag is not blocked by the input lockout; re-stash the user's new viewport and keep the forced extent so the 90-degree crop stays exact
    if (bBakeActive && bakeForcedExtent > 0 && frameBuffer.viewportResizeCommand.bEngineCommandsResize) {
        stashedViewportOffsetX = frameBuffer.viewportResizeCommand.offsetX;
        stashedViewportOffsetY = frameBuffer.viewportResizeCommand.offsetY;
        stashedViewportWidth = frameBuffer.viewportResizeCommand.sizeX;
        stashedViewportHeight = frameBuffer.viewportResizeCommand.sizeY;
        frameBuffer.viewportResizeCommand = {true, stashedViewportOffsetX, stashedViewportOffsetY, bakeForcedExtent, bakeForcedExtent};
    }

    switch (phase) {
        case Phase::Idle:
        {
            for (const entt::entity entity : registry.View<Component::ReflectionProbeComponent, Component::ReflectionProbeBakeRequest>()) {
                if (!bakeQueue.Contains(entity) && !bakeQueue.IsFull()) { bakeQueue.PushBack(entity); }
            }
            registry.Clear<Component::ReflectionProbeBakeRequest>();

            if (state->shadowBake.IsBusy()) { break; }

            while (!bakeQueue.IsEmpty()) {
                const entt::entity next = bakeQueue.Front();
                bakeQueue.RemoveAt(0);
                if (registry.Valid(next) && registry.Has<Component::ReflectionProbeComponent>(next)) {
                    Start(ctx, state, next);
                    return;
                }
            }

            if (bInterbounceBatch) {
                if (bakePass == 1) {
                    stashedBatchInputContext = state->inputContext == Engine::InputContext::Console ? Engine::InputContext::Editor : state->inputContext;
                    state->inputContext = Engine::InputContext::ProbeBake;
                    awaitTimeoutFrames = 0;
                    phase = Phase::AwaitAssembles;
                    return;
                }
                bInterbounceBatch = false;
                interbounceBatch.Clear();
                awaitedAssembles.Clear();
                bakePass = 1;
            }

            bakeBatchTotal = 0;
            return;
        }
        case Phase::Starting:
        {
            stashedProbeConfig = state->lighting.reflectionProbe;

            if (bInterbounceBatch && bakePass == 2) {
                state->lighting.reflectionProbe.bEnabled = true;
                state->lighting.reflectionProbe.intensity = 1.0f;
            } else {
                state->lighting.reflectionProbe.bEnabled = false;
            }

            ApplyProbeBakeHideSet(ctx, state, registry);
            state->editor.selectedEntities.Clear();

            // Console restores via its own prevContext once we steal the context; restoring Console here would strand input in a closed console
            stashedInputContext = state->inputContext == Engine::InputContext::Console ? Engine::InputContext::Editor : state->inputContext;
            state->inputContext = Engine::InputContext::ProbeBake;

            settleFrames = glm::max(1, state->projectConfig.probeBake.settleFrames);

            const Component::WorldTransformRuntime* worldTransform = registry.TryGet<Component::WorldTransformRuntime>(probeEntity);
            const Component::ReflectionProbeComponent* probe = registry.TryGet<Component::ReflectionProbeComponent>(probeEntity);
            if (!worldTransform || !probe) {
                Cancel(ctx, state, registry);
                return;
            }
            capturePosition = worldTransform->translation + worldTransform->rotation * probe->captureOffset;
            bakeProbeId = probe->probeId;
            bakeTargetResolution = probe->resolution == Component::ReflectionProbeComponent::Resolution::Res128 ? 128 : 256;

            bakeSnapshot = {};
            bakeSnapshot.translation[0] = worldTransform->translation.x;
            bakeSnapshot.translation[1] = worldTransform->translation.y;
            bakeSnapshot.translation[2] = worldTransform->translation.z;
            bakeSnapshot.rotation[0] = worldTransform->rotation.w;
            bakeSnapshot.rotation[1] = worldTransform->rotation.x;
            bakeSnapshot.rotation[2] = worldTransform->rotation.y;
            bakeSnapshot.rotation[3] = worldTransform->rotation.z;
            bakeSnapshot.scale[0] = worldTransform->scale.x;
            bakeSnapshot.scale[1] = worldTransform->scale.y;
            bakeSnapshot.scale[2] = worldTransform->scale.z;
            bakeSnapshot.captureOffset[0] = probe->captureOffset.x;
            bakeSnapshot.captureOffset[1] = probe->captureOffset.y;
            bakeSnapshot.captureOffset[2] = probe->captureOffset.z;

            const int32_t crop = glm::clamp(state->projectConfig.probeBake.captureSize, 256, 1280);
            bakeCropSize = static_cast<uint32_t>(crop) & ~1u;
            const uint32_t overscanned = static_cast<uint32_t>(glm::ceil(static_cast<float>(bakeCropSize) * kProbeBakeOverscan));
            bakeForcedExtent = (overscanned + 1u) & ~1u;

            stashedViewportOffsetX = ctx->windowContext.viewportOffsetX;
            stashedViewportOffsetY = ctx->windowContext.viewportOffsetY;
            stashedViewportWidth = ctx->windowContext.viewportWidth;
            stashedViewportHeight = ctx->windowContext.viewportHeight;
            stashedResolutionScale = state->projectConfig.resolutionScale;

            // Force a square native-res render target so the exact-90-degree crop and fovY are aspect-independent.
            state->projectConfig.resolutionScale = 1.0f;
            frameBuffer.viewportResizeCommand = {true, stashedViewportOffsetX, stashedViewportOffsetY, bakeForcedExtent, bakeForcedExtent};

            stashedGIFreeze = state->debug.bGIFreeze;
            state->debug.bGIFreeze = false;

            // GT bake: the path-traced reference replaces the whole lighting path, so the DDGI converge boost and GI freeze are dead work.
            bGroundTruthBake = state->projectConfig.probeBake.bGroundTruth;
            stashedGroundTruthMode = state->lighting.groundTruthMode;
            stashedGroundTruthSpp = state->lighting.groundTruthSpp;
            if (bGroundTruthBake) {
                state->lighting.groundTruthMode = Render::GroundTruthMode::Full;
                state->lighting.groundTruthSpp = glm::max(1, state->projectConfig.probeBake.groundTruthSpp);
            } else if (state->projectConfig.probeBake.bAutoConverge) {
                DDGIConvergeBoostTrigger(state->ddgiConvergeBoost, state->lighting.ddgi);
            }

            phase = Phase::FaceSetup;
            return;
        }
        case Phase::FaceSetup:
        {
            const float aspect = 1.0f;
            const float fovY = 2.0f * glm::atan(static_cast<float>(bakeForcedExtent) / static_cast<float>(bakeCropSize));

            const ProbeFaceOrientation& face = kProbeFaceOrientations[currentFace];
            overrideView = BuildPerspectiveView(capturePosition, face.forward, face.up, aspect, fovY, state->projectConfig.editorCameraNearPlane);
            bViewOverrideActive = true;

            state->requests.RequestRenderReset(Render::RenderReset::Cut);
            if (bGroundTruthBake) {
                state->lighting.bResetGroundTruth = true;
            }
            settleCounter = 0;
            phase = Phase::Settling;
            return;
        }
        case Phase::Settling:
        {
            ++settleCounter;
            if (settleCounter >= settleFrames) {
                if (currentFace == 0 && state->ddgiConvergeBoost.bActive) {
                    return;
                }
                if (state->projectConfig.probeBake.bAutoFreeze) {
                    state->debug.bGIFreeze = true;
                }
                if (bDryRun) {
                    ++currentFace;
                    phase = (currentFace >= 6) ? Phase::Finishing : Phase::FaceSetup;
                    return;
                }
                phase = Phase::CaptureRequested;
            }
            return;
        }
        case Phase::CaptureRequested:
        {
            // Drain any stale pre-bake delivery so it cannot be mistaken for this face
            if (ctx->IsProbeCaptureReady()) {
                ctx->ConsumeProbeCapture();
            }
            frameBuffer.bCaptureProbeFace = true;
            phase = Phase::AwaitDelivery;
            return;
        }
        case Phase::AwaitDelivery:
        {
            if (!ctx->IsProbeCaptureReady()) { return; }

            const Engine::ProbeCaptureStaging& capture = ctx->GetProbeCapture();
            captureSize = capture.captureSize;
            if (captureSize > 0 && capture.pixels.IsAllocated()) {
                const size_t halfCount = static_cast<size_t>(captureSize) * captureSize * 4;
                faceBuffers[currentFace] = Core::HeapArray<uint16_t>(&ctx->memoryManager->AssetsScratch(), Core::AllocTag::EngineContext, halfCount);
                std::memcpy(faceBuffers[currentFace].Data(), capture.pixels.Data(), halfCount * sizeof(uint16_t));
                facePreExposure[currentFace] = capture.preExposure;
            }
            ctx->ConsumeProbeCapture();

            ++currentFace;
            if (currentFace >= 6) {
                phase = Phase::Finishing;
            } else {
                phase = Phase::FaceSetup;
            }
            return;
        }
        case Phase::Finishing:
        {
            state->lighting.reflectionProbe = stashedProbeConfig;
            state->debug.bGIFreeze = stashedGIFreeze;
            if (bGroundTruthBake) {
                state->lighting.groundTruthMode = stashedGroundTruthMode;
                state->lighting.groundTruthSpp = stashedGroundTruthSpp;
                state->lighting.bResetGroundTruth = true;
                bGroundTruthBake = false;
            }
            ClearProbeBakeHideSet(ctx, state, registry);
            state->inputContext = stashedInputContext;
            if (bakeForcedExtent > 0) {
                state->projectConfig.resolutionScale = stashedResolutionScale;
                bPendingExtentRestore = true;
                bakeForcedExtent = 0;
            }
            bViewOverrideActive = false;
            bBakeActive = false;
            bFacesReady = !bDryRun;
            bDryRun = false;

            bool bAllFacesReady = captureSize > 0;
            for (const auto & faceBuffer : faceBuffers) {
                if (!faceBuffer.IsAllocated()) { bAllFacesReady = false; }
            }
            if (bAllFacesReady) {
                Core::InlineString<64> assetName = Core::InlineString<64>::Format("probe_%llu.wprobe", static_cast<unsigned long long>(bakeProbeId));
                Core::Path outputPath = Platform::GetAssetPath() / "probes" / assetName.c_str();

                float bakePreExposure = facePreExposure[0];
                for (const float facePre : facePreExposure) {
                    bakePreExposure = glm::min(bakePreExposure, facePre);
                }
                const size_t texelCount = static_cast<size_t>(captureSize) * captureSize;
                for (uint32_t face = 0; face < 6; ++face) {
                    const float toBake = bakePreExposure / facePreExposure[face];
                    if (toBake == 1.0f) {
                        continue;
                    }
                    uint16_t* halves = faceBuffers[face].Data();
                    for (size_t texel = 0; texel < texelCount; ++texel) {
                        for (size_t channel = 0; channel < 3; ++channel) {
                            uint16_t& half = halves[texel * 4 + channel];
                            half = glm::packHalf1x16(glm::unpackHalf1x16(half) * toBake);
                        }
                    }
                }
                ctx->SubmitProbeAssemble(faceBuffers, captureSize, bakeTargetResolution, outputPath, bakeProbeId, bakeSnapshot, 1.0f / bakePreExposure);

                if (bInterbounceBatch && bakePass == 1 && !awaitedAssembles.IsFull()) {
                    const Engine::IAssetLoader::ProbeInfo* info = registry.Assets().GetProbeInfo(Assets::ProbeID{bakeProbeId});
                    const uint64_t expectedVersion = (info ? info->contentVersion : 0) + 1;
                    awaitedAssembles.PushBack(AwaitedAssemble{bakeProbeId, expectedVersion, probeEntity});
                }
            }

            phase = Phase::Idle;
            return;
        }
        case Phase::AwaitAssembles:
        {
            ++awaitTimeoutFrames;

            Core::InlineVector<AwaitedAssemble, 64> stillPending{};
            bool bAllReady = true;
            for (const AwaitedAssemble& awaited : awaitedAssembles) {
                if (!registry.Valid(awaited.entity) || !registry.Has<Component::ReflectionProbeComponent>(awaited.entity)) { continue; }
                stillPending.PushBack(awaited);

                const auto* runtime = registry.TryGet<Component::ReflectionProbeRuntime>(awaited.entity);
                const Engine::IAssetLoader::ProbeInfo* info = registry.Assets().GetProbeInfo(Assets::ProbeID{awaited.probeId});
                bool bReady = info != nullptr
                    && info->contentVersion >= awaited.expectedVersion
                    && runtime != nullptr
                    && runtime->contentSource == Component::ReflectionProbeComponent::ContentSource::Baked
                    && runtime->contentHandle.IsValid();
                if (bReady) {
                    const Assets::Cubemap* cubemap = registry.Assets().GetCubemap(runtime->contentHandle);
                    bReady = cubemap != nullptr && cubemap->loadState == Assets::Cubemap::LoadState::Loaded;
                }
                if (!bReady) { bAllReady = false; }
            }
            awaitedAssembles = stillPending;

            if (awaitTimeoutFrames > 3600) {
                LOG_ERROR(Engine, "Interbounce probe bake timed out waiting for pass-1 assembles; aborting pass 2.");
                state->inputContext = stashedBatchInputContext;
                bakeQueue.Clear();
                bakeBatchTotal = 0;
                bInterbounceBatch = false;
                interbounceBatch.Clear();
                awaitedAssembles.Clear();
                bakePass = 1;
                phase = Phase::Idle;
                return;
            }

            if (bAllReady) {
                state->inputContext = stashedBatchInputContext;
                bakePass = 2;
                bakeQueue.Clear();
                for (const entt::entity entity : interbounceBatch) {
                    if (bakeQueue.IsFull()) { break; }
                    if (registry.Valid(entity) && registry.Has<Component::ReflectionProbeComponent>(entity)) { bakeQueue.PushBack(entity); }
                }
                bakeBatchTotal = static_cast<uint32_t>(bakeQueue.Size());
                awaitedAssembles.Clear();
                phase = Phase::Idle;
            }
            return;
        }
    }
}

#else

bool ProbeBakeActive(Engine::EngineState*) { return false; }
bool ProbeBakeInFlight(Engine::EngineState*) { return false; }
void ProbeBakeTick(Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry&) {}
void ProbeBakeOverrideView(Engine::EngineState*, Render::RenderView&) {}
void ProbeBakeScrubFrame(Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry&) {}
void ProbeBakeSystem::Start(Engine::EngineContext*, Engine::EngineState*, entt::entity) {}
void ProbeBakeSystem::StartDryRun(Engine::EngineContext*, Engine::EngineState*, entt::entity) {}
void ProbeBakeSystem::EnqueueAllProbes(Engine::EngineState*, Engine::SystemRegistry&) {}
void ProbeBakeSystem::EnqueueAllProbesInterbounce(Engine::EngineState*, Engine::SystemRegistry&) {}
void ProbeBakeSystem::EnqueueProbeInterbounce(Engine::EngineState*, entt::entity) {}
void ProbeBakeSystem::Tick(Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry&) {}
void ProbeBakeSystem::Cancel(Engine::EngineContext*, Engine::EngineState*, Engine::SystemRegistry&) {}

#endif
} // Engine
