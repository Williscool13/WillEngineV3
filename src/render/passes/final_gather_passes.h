//
// Created by William on 2026-07-12.
//

#ifndef WILL_ENGINE_FINAL_GATHER_PASSES_H
#define WILL_ENGINE_FINAL_GATHER_PASSES_H

#include "render/frame_outputs.h"
#include "render/render-graph/render_graph.h"
#include "render/renderer_types.h"
#include "core/types/extent.h"

namespace Render
{
struct ViewFamily;
}

namespace Render
{
class PipelineManager;

inline const StringID RESTIR_DIFFUSE_RATIO = "restir_diffuse_ratio"_sid;
inline const StringID GI_SCREEN_DIFFUSE = "gi_screen_diffuse"_sid;
inline const StringID GI_GATHER_SH_R = "gi_gather_sh_r"_sid;
inline const StringID GI_GATHER_SH_G = "gi_gather_sh_g"_sid;
inline const StringID GI_GATHER_SH_B = "gi_gather_sh_b"_sid;
inline const StringID GI_GATHER_DATA = "gi_gather_data"_sid;
inline const StringID GI_GATHER_GUIDE = "gi_gather_guide"_sid;
inline const StringID GI_GATHER_RAW_SH_R = "gi_gather_raw_sh_r"_sid;
inline const StringID GI_GATHER_RAW_SH_G = "gi_gather_raw_sh_g"_sid;
inline const StringID GI_GATHER_RAW_SH_B = "gi_gather_raw_sh_b"_sid;
inline const StringID GI_GATHER_TMP_SH_R = "gi_gather_tmp_sh_r"_sid;
inline const StringID GI_GATHER_TMP_SH_G = "gi_gather_tmp_sh_g"_sid;
inline const StringID GI_GATHER_TMP_SH_B = "gi_gather_tmp_sh_b"_sid;
inline const StringID GI_GATHER_SKY_VIS = "gi_gather_sky_vis"_sid;
inline const StringID GI_GATHER_RAW_SKY_VIS = "gi_gather_raw_sky_vis"_sid;
inline const StringID GI_GATHER_TMP_SKY_VIS = "gi_gather_tmp_sky_vis"_sid;
inline const StringID GI_GATHER_RESOLVED = "gi_gather_resolved"_sid;
inline const StringID GI_GATHER_HISTORY = "gi_gather_history"_sid;
inline const StringID GI_GATHER_FAST = "gi_gather_fast"_sid;
inline const StringID GI_GATHER_SKY_VIS_HISTORY = "gi_gather_sky_vis_history"_sid;
inline const StringID GI_GATHER_NOISE = "gi_gather_noise"_sid;
inline const StringID GI_GATHER_GUIDE_NORMAL = "gi_gather_guide_normal"_sid;
inline const StringID OBJECT_MOTION = "object_motion"_sid;
inline const StringID GI_DECONSTRUCT_TARGET = "gi_deconstruct_target"_sid;
inline const StringID GI_GATHER_DEBUG_TARGET = "gi_gather_debug_target"_sid;

inline constexpr uint32_t GI_GATHER_MAX_RAYS_PER_PIXEL = 8u;

/** RGBA16F: xy = gbuffer MV minus camera-static reprojection, z = linear viewZ, w = motion blur mask. */
RDGTexture SetupObjectMotion(RenderGraph& graph, PipelineManager* pipelineManager, Core::Extent2D renderExtent, const SceneResources& scene, const RenderTargets& targets, uint32_t sceneIndex);

/**
 * bDebugView disables the screen tier so debug color is not fed back as radiance. maxRayRadiance 0 = off.
 * @param graph
 * @param pipelineManager
 * @param viewFamily
 * @param renderExtent
 * @param scene
 * @param targets
 * @param radianceCache
 * @param ddgi
 * @param worldGrid probeGrid is optional; invalid passes a null grid address
 * @param gtao bent normals for the upscale; invalid when GTAO is off
 * @param sceneIndex
 * @param frameNumber
 * @param bDenoise
 * @param bTemporalFilter Counter accumulation of the resolved output against carried history; off = this frame's resolve only (raw-signal inspection).
 * @param raysPerPixel Gather rays per half-res pixel, clamped to [1, GI_GATHER_MAX_RAYS_PER_PIXEL]. Uniform across the frame, so cost is flat and rays stay coherent; relative noise falls as 1/sqrt(n), which is the only lever on dark bright-to-dark gradients where a single ray finds a bright aperture too rarely.
 * @param bDebugView A GI-gather debug view is active; disable the screen tier so the debug color written into the composite is not fed back as radiance.
 * @param bDisableScreenTier Disable the lit-history screen tier so ray hits resolve only against world-space sources; set while the GI field is frozen (lit history is view-dependent and keeps evolving, which face-seams probe bakes).
 * @param bQuarterRes Gather at quarter render resolution instead of half: 1/4 the rays and denoise work; the upscale footprint spans 4x4 full-res pixels per gather texel, so sub-footprint detail leans harder on the guides and history.
 * @param bounceIntensity The radiance cache's DDGI bounce scale; the probe tier uses the same scale so cache and probes agree at a hit.
 * @param maxRayRadiance DDGI ray firefly cap, shared by gather samples; 0 = off
 * @return invalid when a required input is missing
 */
FinalGatherFrame SetupFinalGather(RenderGraph& graph, PipelineManager* pipelineManager, const Render::ViewFamily& viewFamily, Core::Extent2D renderExtent, const SceneResources& scene, const RenderTargets& targets,
    const RadianceCacheFrame& radianceCache, const DDGIFrame& ddgi, const WorldGridFrame& worldGrid, const GTAOFrame& gtao, uint32_t sceneIndex, uint64_t frameNumber,
    bool bDenoise, bool bTemporalFilter, uint32_t raysPerPixel, bool bDebugView, bool bDisableScreenTier, bool bQuarterRes, float bounceIntensity, float maxRayRadiance);

/**
 * mode: 1 cache cell hash, 2 cache radiance, 3 Chebyshev weights, 4 dominant-probe distance margin, 5 coverage/cascade, 6 raw DDGI irradiance.
 * @param graph
 * @param pipelineManager
 * @param renderExtent
 * @param scene
 * @param targets
 * @param radianceCache
 * @param ddgi
 * @param sceneIndex
 * @param mode 1 cache cell identity hash, 2 cache radiance/servability, 3 DDGI Chebyshev-gate weight fractions, 4 dominant-probe mean-vs-distance margin, 5 coverage/confidence/serving cascade, 6 raw DDGI irradiance
 */
void SetupGIDeconstruct(RenderGraph& graph, PipelineManager* pipelineManager, Core::Extent2D renderExtent, const SceneResources& scene, const RenderTargets& targets, const RadianceCacheFrame& radianceCache,
    const DDGIFrame& ddgi, uint32_t sceneIndex, int32_t mode);

/**
 * bQuarterRes must match this frame's SetupFinalGather.
 * @param graph
 * @param pipelineManager
 * @param renderExtent
 * @param gather this frame's SetupFinalGather output
 * @param mode UI mode: 1 resolved irradiance, 2 fallback tier, 3 hit distance, 4 accumulation, 5 first-ray escape
 * @param bQuarterRes Must match the SetupFinalGather that produced this frame's gather targets.
 */
void SetupGIGatherDebug(RenderGraph& graph, PipelineManager* pipelineManager, Core::Extent2D renderExtent, const FinalGatherFrame& gather, int32_t mode, bool bQuarterRes);
} // Render

#endif //WILL_ENGINE_FINAL_GATHER_PASSES_H
