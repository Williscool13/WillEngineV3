//
// Created by William on 2026-05-08.
//

#ifndef WILL_ENGINE_ENGINE_ASSERT_H
#define WILL_ENGINE_ENGINE_ASSERT_H

#include "log.h"
#include "category_logger.h"

#ifndef WDEBUG
    #define ENGINE_ASSERT(category, cond, fmt, ...) ((void)0)
#else
    #define ENGINE_ASSERT(category, cond, fmt, ...) \
        do { \
            if (!(cond)) { \
                LOG_CRITICAL(category, "Assert failed [" #cond "]: " fmt, ##__VA_ARGS__); \
                Utils::CategoryLogger::Flush(); \
                __debugbreak(); \
            } \
        } while(0)
#endif

#endif //WILL_ENGINE_ENGINE_ASSERT_H
