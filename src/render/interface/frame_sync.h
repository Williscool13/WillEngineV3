//
// Created by William on 2025-12-12.
//

#ifndef WILL_ENGINE_FRAME_SYNC_H
#define WILL_ENGINE_FRAME_SYNC_H

#include <mutex>
#include <imgui/imgui_threaded_rendering.h>

#include "core/containers/array.h"
#include "core/containers/inline_queue.h"
#include "core/memory/memory_manager.h"
#include "core/threading/semaphore.h"
#include "render/interface/render_interface.h"

namespace Render
{
struct FrameSync
{
    FrameSync() = default;

    explicit FrameSync(Core::MemoryManager& memoryManager);

    ~FrameSync() = default;

    Core::Array<FrameBuffer, FRAME_BUFFER_COUNT + 1> frameBuffers{};
    Core::Array<ImDrawDataSnapshot, FRAME_BUFFER_COUNT + 1> imguiDataSnapshots{};
    ImTextureQueue imguiTextureQueue{};
    std::mutex imguiTextureQueueMutex;
public: // Engine Thread
    /**
     * Gets the frame buffer from 3 FIFs ago, used to collect readbacks.
     * Called from Engine. Do NOT call in render thread.
     * @return
     */
    FrameBuffer* GetFrameBufferMinusFIF() { return &frameBuffers[(currentFrameBufferIndex + 1) % frameBuffers.Size()]; }
    /**
     * Called from Engine. Do NOT call in render thread.
     * @return
     */
    FrameBuffer* GetCurrentFrameBuffer() { return &frameBuffers[currentFrameBufferIndex]; }
    ImDrawDataSnapshot* GetCurrentImguiSnapshot() { return &imguiDataSnapshots[currentFrameBufferIndex]; }
    void NextFrameBuffer() { currentFrameBufferIndex = (currentFrameBufferIndex + 1) % frameBuffers.Size(); }

    uint32_t currentFrameBufferIndex{};


public: // Render Thread
    void NextRenderFrame() { currentRenderFrame = (currentRenderFrame + 1) % renderFrameBuffer.Size(); }

    uint32_t currentRenderFrame{};
    /**
     * The frameBuffer index to use for each render FIF
     */
    Core::Array<uint32_t, FRAME_BUFFER_COUNT> renderFrameBuffer{};


    /** Tokens for the game thread: render releases one per rendered frame, game acquires one per published snapshot. Seeded to pipeline depth. */
    Core::Semaphore gameFrames{FRAME_BUFFER_COUNT};
    /** Tokens for the render thread: game releases one per published snapshot. */
    Core::Semaphore renderFrames{};
};
} // Render

#endif //WILL_ENGINE_FRAME_SYNC_H
