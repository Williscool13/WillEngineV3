//
// Created by William on 2026-02-23.
//

#ifndef WILL_ENGINE_UTILS_LOG_H
#define WILL_ENGINE_UTILS_LOG_H

#include <atomic>
#include <spdlog/spdlog.h>
#include "category_logger.h"

namespace Utils
{
inline spdlog::logger* CachedCategoryLogger(LogCategory category)
{
    static std::atomic<spdlog::logger*> cached[static_cast<int>(LogCategory::Count)] = {};
    const int i = static_cast<int>(category);
    spdlog::logger* logger = cached[i].load(std::memory_order_relaxed);
    if (!logger) {
        logger = spdlog::get(kCategoryNames[i]).get();
        cached[i].store(logger, std::memory_order_relaxed);
    }
    return logger;
}
} // Utils

#define LOG_TRACE(category, fmt, ...) \
    SPDLOG_LOGGER_TRACE(Utils::CachedCategoryLogger(Utils::LogCategory::category), fmt, ##__VA_ARGS__)
#define LOG_DEBUG(category, fmt, ...) \
    SPDLOG_LOGGER_DEBUG(Utils::CachedCategoryLogger(Utils::LogCategory::category), fmt, ##__VA_ARGS__)
#define LOG_INFO(category, fmt, ...) \
    SPDLOG_LOGGER_INFO(Utils::CachedCategoryLogger(Utils::LogCategory::category), fmt, ##__VA_ARGS__)
#define LOG_WARN(category, fmt, ...) \
    SPDLOG_LOGGER_WARN(Utils::CachedCategoryLogger(Utils::LogCategory::category), fmt, ##__VA_ARGS__)
#define LOG_ERROR(category, fmt, ...) \
    SPDLOG_LOGGER_ERROR(Utils::CachedCategoryLogger(Utils::LogCategory::category), fmt, ##__VA_ARGS__)
#define LOG_CRITICAL(category, fmt, ...) \
    SPDLOG_LOGGER_CRITICAL(Utils::CachedCategoryLogger(Utils::LogCategory::category), fmt, ##__VA_ARGS__)

#define LOG_FLUSH(category) \
    do { \
        auto* _logger = Utils::CachedCategoryLogger(Utils::LogCategory::category); \
        if (_logger) { _logger->flush(); } \
    } while(0)

#endif //WILL_ENGINE_UTILS_LOG_H
