//
// Created by William on 2025-12-14.
//

#ifndef WILL_ENGINE_TIME_MANAGER_H
#define WILL_ENGINE_TIME_MANAGER_H

#include <chrono>
#include "time_frame.h"

namespace Core
{
class TimeManager
{
public:
    TimeManager();

    void Reset();

    /** @param fixedDelta seconds this tick advances; negative uses wall time since the last tick */
    void UpdateGame(float fixedDelta);

    void UpdateRender();

    [[nodiscard]] const TimeFrame& GetTime() const { return currentTime; }

private:
    TimeFrame currentTime{};
    float smoothedGameDeltaTime{0.0f};
    float smoothedRenderDeltaTime{0.0f};
    std::chrono::time_point<std::chrono::steady_clock> startTime;
    std::chrono::time_point<std::chrono::steady_clock> lastTime;
    std::chrono::steady_clock::time_point lastRenderTime;
};
} // Core

#endif //WILL_ENGINE_TIME_MANAGER_H
