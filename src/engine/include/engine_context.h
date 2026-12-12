//
// Created by William on 2025-12-14.
//

#ifndef WILL_ENGINE_ENGINE_CONTEXT_H
#define WILL_ENGINE_ENGINE_CONTEXT_H

#include <cstdint>
#include <atomic>
#include <mutex>
#include <string_view>
#include <utility>
#include <clay.h>

#include "core/containers/inline_function.h"
#include "core/containers/heap_array.h"
#include "core/containers/inline_path.h"
#include "core/containers/inline_vector.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/memory/virtual_arena.h"
#include "core/time/time_frame.h"
#include "assets/resources/environment_map/probe_format.h"
#include "render/frame_stamp_ring.h"
#include "render/pipelines/pipeline_manager.h"
#include "engine/toast/toast.h"

namespace Assets
{
class MaterialTypeRegistry;
}

namespace Render
{
struct RendererStatisticsManager;
class VsyncGridPublisher;
}

namespace enki
{
class TaskScheduler;
}

namespace Utils
{
class CategoryLogger;
}

namespace Render
{
struct FrameBuffer;
}

namespace Audio
{
class AudioManager;
}

namespace Physics
{
class PhysicsWorld;
}

namespace Render
{
struct VulkanContext;
struct ResourceManager;
}

namespace Engine
{
class MaterialManager;
class IMaterialStore;
class MaterialUploadDirty;
class MaterialChangedDirty;
class InstanceStore;
class InstanceRecords;
class InstanceWorldBounds;
class InstanceBoundsChanges;
class InstanceDirty;
class ModelStore;
class DeformStore;
class ContactIndex;
class TriLightStore;
class AnalyticLightStore;
struct LocalShadowSelection;
class AssetManager;
class IAssetLoader;
class SystemGraph;
class SystemRegistry;
class WillEngine;
struct GameAPI;
class FramePacing;
}

struct ImGuiContext;

namespace Core
{
class MemoryManager;
} // Core

namespace Engine
{
struct EngineState;

struct WindowContext
{
    uint32_t windowWidth;
    uint32_t windowHeight;

    uint32_t viewportWidth;
    uint32_t viewportHeight;
    uint32_t viewportOffsetX;
    uint32_t viewportOffsetY;
};


struct RadianceCacheStatsSnapshot
{
    uint32_t occupiedSlots{};
    uint32_t cellsCarried{};
    uint32_t cellsEvicted{};
    uint32_t insertsFailed{};
    uint32_t cellsShaded{};
};

/** Layout mirrors Render::ReGIRCursorCell (memcpy'd). */
struct ReGIRCursorCell
{
    uint32_t valid{};
    uint32_t level{};
    int32_t cell[3]{};
    uint32_t slot{};
    uint32_t entryCount{};
    float totalMass{};
    uint32_t topKey[8]{};
    float topShare[8]{};
    uint32_t topLightCount[8]{};
    float topPos[24]{};
};

struct ReGIRStatsSnapshot
{
    uint32_t activeCells{};
    uint32_t insertsFailed{};
    uint32_t gatherOverflow{};
    uint32_t coneRejected{};
    ReGIRCursorCell cursor{};
};

/** Layout mirrors Render::WorldGridCursorCell (memcpy'd). */
struct WorldGridCursorCell
{
    uint32_t valid{};
    uint32_t level{};
    uint32_t cell[3]{};
    uint32_t flatIndex{};
    float aabbMin[3]{};
    float aabbMax[3]{};
    uint32_t analyticKept{};
    uint32_t analyticInRange{};
    float analyticPower{};
    uint32_t meshletKept{};
    uint32_t meshletInRange{};
    float meshletPower{};
    uint32_t topLightIdx[8]{};
    uint32_t topLightType[8]{};
    float topLightPower[8]{};
    float topLightRange[8]{};
    float topLightPos[24]{};
    uint32_t topMeshletIdx[8]{};
    uint32_t topMeshletLightCount[8]{};
    float topMeshletPower[8]{};
    float topMeshletCenter[24]{};
};

/** pixels are S x S RGBA16F half-floats (4 per texel). */
struct ProbeCaptureStaging
{
    Core::HeapArray<uint16_t> pixels{};
    uint32_t captureSize{0};
    float preExposure{1.0f};
    std::atomic<bool> bReady{false};
};

struct ShadowBakeCaptureStaging
{
    Core::HeapArray<uint16_t> pixels{};
    uint64_t requestId{0};
    uint32_t resolution{0};
    std::atomic<bool> bReady{false};
};

/** Face buffers are S x S RGBA16F, moved in. */
struct ProbeAssembleStaging
{
    Core::HeapArray<uint16_t> faces[6]{};
    uint32_t captureSize{0};
    uint32_t targetResolution{0};
    Core::Path outputPath{};
    uint64_t probeId{0};
    Assets::ProbeBakeSnapshot snapshot{};
    float radianceScale{1.0f};
    std::atomic<bool> bPending{false};
};

enum class AssetGenerateState : uint8_t
{
    Queued,
    Done,
    Failed,
};

/** One target of the last generate request; rejectReason is set when it was never queued. */
struct AssetGenerateRecord
{
    Core::Path source{};
    Core::Path output{};
    const char* kind{""};
    const char* rejectReason{nullptr};
    AssetGenerateState state{AssetGenerateState::Queued};
    uint64_t requestTicksNs{0};
    double seconds{0.0};
};

inline constexpr uint32_t MAX_ASSET_GENERATE_RECORDS = 256;

/** Written by engine, consumed by game.  */
struct EngineFrameStatus
{
    bool bScreenshotInFlight{false};
    bool bRenderingDisabled{false};
    bool bAssetGenerationPending{false};
    bool bEmissiveLightsPipelineReady{false};
    float gameWorkMs{0.0f};
};

struct RescanRequests
{
    bool bResources{false};
    bool bScenes{false};
    /** Atomic because asset worker threads raise it */
    std::atomic<bool> bMaterials{false};
};

inline constexpr size_t MAX_ASSET_RESOLVES_PER_TICK = 2048;

struct PublishedTimeFrame
{
    void Publish(const Core::TimeFrame& frame)
    {
        std::lock_guard lock(mutex);
        published = frame;
    }

    Core::TimeFrame Get()
    {
        std::lock_guard lock(mutex);
        return published;
    }

private:
    std::mutex mutex{};
    Core::TimeFrame published{};
};

/** Reached only through SystemRegistry::Service / ServiceMut, which check them against the caller's access set, and SystemRegistry::Assets. */
class EngineServices
{
    AssetManager* assetManager{nullptr};
    IAssetLoader* assetLoader{nullptr};
    MaterialManager* materialManager{nullptr};
    IMaterialStore* materialStore{nullptr};
    MaterialUploadDirty* materialUploadDirty{nullptr};
    MaterialChangedDirty* materialChangedDirty{nullptr};
    InstanceStore* instanceStore{nullptr};
    InstanceRecords* instanceRecords{nullptr};
    InstanceWorldBounds* instanceWorldBounds{nullptr};
    InstanceBoundsChanges* instanceBoundsChanges{nullptr};
    InstanceDirty* instanceDirty{nullptr};
    ModelStore* modelStore{nullptr};
    DeformStore* deformStore{nullptr};
    TriLightStore* triLightStore{nullptr};
    AnalyticLightStore* analyticLightStore{nullptr};
    LocalShadowSelection* localShadowSelection{nullptr};
    Audio::AudioManager* audioManager{nullptr};
    Physics::PhysicsWorld* physicsWorld{nullptr};
    ContactIndex* contactIndex{nullptr};
    /** Only set while the PrepareFrame phase runs. */
    Render::FrameBuffer* frameBuffer{nullptr};

    friend class SystemRegistry;
    friend class WillEngine;
};

struct EngineContext
{
    WindowContext windowContext{};

    enki::TaskScheduler* scheduler{nullptr};
    SystemGraph* systemGraph{nullptr};
    const GameAPI* gameApi{nullptr};
    Core::MemoryManager* memoryManager{nullptr};
    Core::VirtualArena gameplayArena{};
    Core::VirtualArena editorArena{};

    Utils::CategoryLogger* engineLogger{nullptr};
    EngineServices services{};
    Render::PipelineManager* pipelineManager{nullptr};
    Assets::MaterialTypeRegistry* materialTypes{nullptr};

    // Global Fn
    //   Defined by engine called by game
    Core::InlineFunction<void(bool)> setCursorHiddenFn;
    Core::InlineFunction<void(bool)> setTextInputActiveFn;
    /** System clipboard (Platform/clipboard.h) bound to the engine window; privateFormat may be null. */
    Core::InlineFunction<bool(std::string_view, const char*)> setClipboardTextFn;
    Core::InlineFunction<bool(Core::Vector<char>&, const char*)> getClipboardTextFn;
    Core::InlineFunction<bool(const char*)> hasClipboardTextFn;
    //   Defined by game called by engine
    Core::InlineFunction<void(EngineContext*, EngineState*)> playStartFn;
    Core::InlineFunction<void(EngineContext*, EngineState*)> playStopFn;

    // Imgui
    bool bImguiKeyboardCaptured = false;
    bool bImguiMouseCaptured = false;
    bool bImGuiWantsTextInput = false;
    bool bDrawGameImgui = false;
    uint64_t lastKnownStableIdUnderCursor{0};
    // ImGui texture preview (routed through engine DLL where Vulkan fn ptrs are loaded) handles are opaque uint64_t (VkImageView, VkDescriptorSet)
    Core::InlineFunction<uint64_t(uint64_t)> addImguiTextureFn;
    Core::InlineFunction<void(uint64_t)> removeImguiTextureFn;

    uint64_t currentRenderFrame{0};
    EngineFrameStatus frameStatus{};
    PublishedTimeFrame publishedTimeFrame{};
    Render::RendererStatisticsManager* rendererStatistics{nullptr};
    Render::FrameStageStamps frameStageStamps{};
    const Render::VsyncGridPublisher* vsyncGrid{nullptr};
    /** Engine thread only. */
    const FramePacing* framePacingOverride{nullptr};

    RadianceCacheStatsSnapshot radianceCacheStats{};
    ReGIRStatsSnapshot regirStats{};
    WorldGridCursorCell worldGridCursor{};

    ProbeCaptureStaging probeCapture{};

    /**
     * @returns true when a probe-face capture has been delivered by the renderer and not yet consumed.
     */
    bool IsProbeCaptureReady() const { return probeCapture.bReady.load(std::memory_order_acquire); }
    const ProbeCaptureStaging& GetProbeCapture() const { return probeCapture; }
    void ConsumeProbeCapture() { probeCapture.bReady.store(false, std::memory_order_release); }

    ProbeAssembleStaging probeAssemble{};

    ShadowBakeCaptureStaging shadowBakeCapture{};

    /** Moves the 6 face buffers; the engine forwards them to the asset generator next frame. */
    void SubmitProbeAssemble(Core::HeapArray<uint16_t>* faces, uint32_t captureSize, uint32_t targetResolution, const Core::Path& outputPath, uint64_t probeId, const Assets::ProbeBakeSnapshot& snapshot, float radianceScale)
    {
        for (uint32_t face = 0; face < 6; ++face) { probeAssemble.faces[face] = std::move(faces[face]); }
        probeAssemble.captureSize = captureSize;
        probeAssemble.targetResolution = targetResolution;
        probeAssemble.outputPath = outputPath;
        probeAssemble.probeId = probeId;
        probeAssemble.snapshot = snapshot;
        probeAssemble.radianceScale = radianceScale;
        probeAssemble.bPending.store(true, std::memory_order_release);
    }

    /**
     * @returns true when a bake has been submitted for assembly and not yet forwarded.
     */
    bool IsProbeAssemblePending() const { return probeAssemble.bPending.load(std::memory_order_acquire); }

    RescanRequests rescan{};
    ToastQueue toasts{};

    /**
     * Editor builds only, engine thread. Replaces assetGenerateRecords with one record per path; the path "missing" expands to every source with no output yet.
     * An explicit path always regenerates; bRegenerateTextures also rebakes a model's existing textures.
     */
    Core::InlineFunction<void(Core::Span<const char* const> paths, bool bRegenerateTextures)> requestAssetGenerateFn;
    Core::InlineVector<AssetGenerateRecord, MAX_ASSET_GENERATE_RECORDS> assetGenerateRecords{};

    void* gameState{nullptr};
    size_t gameStateSize{0};
    /**
     * Whether game DLL is loaded
     */
    bool bGameLoaded{false};

    template<typename T>
    T* GetGameState() { return static_cast<T*>(gameState); }
};
} // Engine

#endif //WILL_ENGINE_ENGINE_CONTEXT_H
