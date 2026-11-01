//
// Created by William on 2026-04-11.
//

#include "frame_sync.h"

namespace Render
{
FrameSync::FrameSync(Core::MemoryManager& memoryManager)
{
    constexpr Core::AllocTag kFrameTags[] = {
        Core::AllocTag::FrameSync0, Core::AllocTag::FrameSync1,
        Core::AllocTag::FrameSync2, Core::AllocTag::FrameSync3,
    };
    constexpr const char* kFrameNames[] = {"frame0", "frame1", "frame2", "frame3"};
    for (size_t i = 0; i < frameBuffers.Size(); ++i) {
        frameBuffers[i].Initialize(memoryManager.Virtual(), kFrameTags[i], kFrameNames[i]);
    }
}
} // Render
