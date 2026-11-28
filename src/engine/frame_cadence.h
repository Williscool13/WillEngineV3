//
// Created by William on 2026-11-28.
//

#ifndef WILL_ENGINE_FRAME_CADENCE_H
#define WILL_ENGINE_FRAME_CADENCE_H

#include <cstdint>

#include "core/containers/ring_buffer.h"
#include "core/types/math.h"

namespace Engine
{
struct FrameCadenceSample
{
    int64_t tickStartUs{0};
    int64_t handoffUs{0};
    uint64_t renderFrame{0};
    float contentDtMs{0.0f};
    float gameWaitMs{0.0f};
    uint32_t ticks{0};
    glm::vec3 cameraPos{0.0f};
    glm::vec3 cameraForward{0.0f, 0.0f, -1.0f};
};

/** One sample per handoff, oldest first. */
struct FrameCadence
{
    static constexpr uint32_t CAPACITY = 1024;

    Core::RingBuffer<FrameCadenceSample, CAPACITY> samples{};
    /** Game frame count at the last handoff, for each sample's ticks. */
    uint64_t lastFrameCount{0};
};
} // Engine

#endif //WILL_ENGINE_FRAME_CADENCE_H
