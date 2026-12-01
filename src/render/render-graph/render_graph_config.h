//
// Created by William on 2025-12-28.
//

#ifndef WILL_ENGINE_RENDER_GRAPH_CONFIG_H
#define WILL_ENGINE_RENDER_GRAPH_CONFIG_H
#include <cstdint>

#include "render/interface/render_interface.h"

namespace Render
{
inline constexpr uint32_t IMPORTED_RESOURCES_PHYSICAL_LIFETIME = Render::FRAME_BUFFER_COUNT * 2;
inline constexpr uint64_t HOST_BUFFER_MIN_CAPACITY = 4096;
} // Render

#endif //WILL_ENGINE_RENDER_GRAPH_CONFIG_H