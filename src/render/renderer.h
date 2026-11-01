//
// Created by William on 2026-04-16.
//

#ifndef WILL_ENGINE_RENDERER_H
#define WILL_ENGINE_RENDERER_H

#include "render/passes/geometry_passes.h"
#include "render/passes/lighting_passes.h"
#include "render/passes/restir_passes.h"
#include "render/passes/reflection_passes.h"
#include "render/passes/denoising_passes.h"
#include "render/passes/nrd_denoiser.h"
#include "render/passes/ambient_occlusion_passes.h"
#include "render/passes/shadow_passes.h"
#include "render/passes/scene_passes.h"
#include "render/passes/anti_aliasing_passes.h"
#include "render/passes/ui_passes.h"
#include "render/passes/raytracing_passes.h"
#include "render/passes/debug_passes.h"
#include "render/passes/ddgi_passes.h"
#include "render/passes/final_gather_passes.h"
#include "render/passes/occlusion_passes.h"
#include "render/passes/volumetric_fog_passes.h"

#include "render/renderer_types.h"
#include "render/render-graph/render_graph.h"
#include "render/types/render_types.h"
#include "core/types/extent.h"

namespace Render
{
class PipelineManager;

RDGTexture SetupPostProcessing(RenderGraph& graph,
                             PipelineManager* pipelineManager,
                             const Render::ViewFamily& viewFamily,
                             Core::Extent2D renderExtent,
                             Core::Extent2D preAaExtent,
                             Core::Extent2D displayExtent,
                             const RenderTargets& targets,
                             const SceneResources& scene,
                             float deltaTime,
                             uint64_t frameNumber,
                             float preExposure);
} // Render

#endif //WILL_ENGINE_RENDERER_H
