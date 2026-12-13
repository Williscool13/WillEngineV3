//
// Created by William on 2026-04-11.
//

#include "frame_sync.h"

namespace Render
{
FrameSync::FrameSync(Core::MemoryManager& memoryManager)
{
    constexpr Core::AllocTag FRAME_TAGS[] = {
        Core::AllocTag::FrameSync0, Core::AllocTag::FrameSync1,
        Core::AllocTag::FrameSync2, Core::AllocTag::FrameSync3,
    };
    constexpr const char* FRAME_NAMES[] = {"frame0", "frame1", "frame2", "frame3"};
    for (size_t i = 0; i < frameBuffers.Size(); ++i) {
        frameBuffers[i].Initialize(memoryManager.Virtual(), FRAME_TAGS[i], FRAME_NAMES[i]);
    }
}
} // Render
