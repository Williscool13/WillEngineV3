//
// Created by William on 2026-04-19.
//

#ifndef WILL_ENGINE_RENDERER_TYPES_H
#define WILL_ENGINE_RENDERER_TYPES_H
#include "core/string_id.h"
#include "render/render-graph/render_graph_handles.h"

namespace Render
{
// Cull tallies, dispatch counts, radiance-cache stats
#if WILL_EDITOR
inline constexpr bool GPU_STATS_ENABLED = true;
#else
inline constexpr bool GPU_STATS_ENABLED = false;
#endif

/** Per-frame targets shared across systems. Histories are last frame's versions and are invalid when nothing was produced then. */
struct RenderTargets
{
    RDGTexture visibility;

    // GBuffer
    RDGTexture gbufferOne;
    RDGTexture gbufferOneHistory;
    RDGTexture gbufferTwo;
    RDGTexture shadowOriginOffset;
    RDGTexture shadows;

    // Any purpose textures for use between gbuffer and color output. Same format as color output.
    RDGTexture intermediateOne;
    RDGTexture intermediateTwo;

    RDGTexture colorOutput;
    RDGTexture depthStencil;
    RDGTexture depthCopy;
    RDGTexture depthCopyHistory;
    RDGTexture stableId;

    // Lit scene before fog and overlays, written by the Lit Color Snapshot
    RDGTexture litSnapshot;
    RDGTexture litSnapshotHistory;
    // litSnapshot without fog, LIT_COLOR_PREOVERLAY with fog. Invalid when neither FSR2 nor exposure metering reads it
    RDGTexture preOverlayColor;

    // Declared in RecordFrameSetup when the ReSTIR path runs the screen-space gather
    RDGTexture restirDiffuseRatio;
    RDGTexture giScreenDiffuse;
    RDGTexture giScreenDiffuseHistory;

    // SetupObjectMotion output, valid when the gather or motion blur reads it
    RDGTexture objectMotion;
    // Written by the reflection denoise, read by FSR2 and motion blur
    RDGTexture reflectionVirtualMotion;
};
} // Render

#endif //WILL_ENGINE_RENDERER_TYPES_H
