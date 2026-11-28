//
// Created by William on 2025-12-24.
//

#ifndef WILL_ENGINE_THREAD_UTILS_H
#define WILL_ENGINE_THREAD_UTILS_H

#include <chrono>

namespace Platform
{
void SetThreadName(const char* name);


/**
 * Sleeps on a high resolution waitable timer, then spins the last stretch, so the wake lands within a few us of deadline.
 * @param deadline
 */
void PreciseSleepUntil(std::chrono::steady_clock::time_point deadline);
} // Platform

#endif //WILL_ENGINE_THREAD_UTILS_H