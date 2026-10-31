//
// Created by William on 2025-12-14.
//

#ifndef WILL_ENGINE_TIME_FRAME_H
#define WILL_ENGINE_TIME_FRAME_H

#include <cstdint>

namespace Core
{
struct TimeFrame
{
    float deltaTime;
    float totalTime;
    uint64_t frameCount;
    float gameFps;

    float renderDeltaTime;
    float renderTotalTime;
    float renderFps;

    // Written by Render Thread
    float renderWallMs;
    float renderWorkMs;
    float gpuFrameMs;
    float gpuWaitMs;
    float presentWaitMs;

    // Written by Game Thread at handoff
    float gameWorkMs;
};

/** Whichever takes the most of the frame. GPU counts time blocked on its fence, which also covers work no timed pass sees. Pacing when nothing fills the frame. */
inline const char* FrameLimiter(const TimeFrame& frame)
{
    constexpr float FULL_FRAME_SHARE = 0.6f;
    const float gpu = frame.gpuFrameMs > frame.gpuWaitMs ? frame.gpuFrameMs : frame.gpuWaitMs;
    const char* name = "GPU";
    float largest = gpu;
    if (frame.gameWorkMs > largest) {
        name = "Game";
        largest = frame.gameWorkMs;
    }
    if (frame.renderWorkMs > largest) {
        name = "Render";
        largest = frame.renderWorkMs;
    }
    if (frame.presentWaitMs > largest) {
        name = "Present";
        largest = frame.presentWaitMs;
    }
    return largest < frame.renderWallMs * FULL_FRAME_SHARE ? "Pacing" : name;
}
} // Core

using TimeFrame = Core::TimeFrame;

#endif //WILL_ENGINE_TIME_FRAME_H
