#ifndef WILL_ENGINE_RENDER_MATERIAL_H
#define WILL_ENGINE_RENDER_MATERIAL_H

#include "core/string_id.h"
#include "render/shaders/model_interop.h"

namespace Render
{
struct RenderMaterial
{
    MaterialProperties props{};
    StringID fragmentShader{};
    StringID lightingShader{};
};
} // Render

#endif //WILL_ENGINE_RENDER_MATERIAL_H
