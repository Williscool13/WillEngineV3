#ifndef WILL_ENGINE_DEBUG_LINE_H
#define WILL_ENGINE_DEBUG_LINE_H

#include <cstdint>

#include <glm/glm.hpp>

namespace Core
{
struct DebugLine
{
    glm::vec3 start;
    glm::vec3 end;
    glm::vec4 color{0.0f, 1.0f, 0.0f, 1.0f};
    float width{0.05f};
    uint64_t stableId{0};
};
} // Core

#ifdef WDEBUG
#define DEBUG_ADD_LINE(container, ...) container.PushBack(__VA_ARGS__)
#else
#define DEBUG_ADD_LINE(container, ...) ((void)0)
#endif

#endif //WILL_ENGINE_DEBUG_LINE_H
