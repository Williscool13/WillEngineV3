//
// Created by William on 2025-12-22.
//

#ifndef WILL_ENGINE_DEBUG_HOTKEYS_H
#define WILL_ENGINE_DEBUG_HOTKEYS_H

#include <iterator>

#include "render/interface/render_interface.h"
#include "engine/input/input_frame.h"
#include "render/shaders/common_interop.h"

namespace Engine
{
struct DebugHotkey
{
    Key key;
    const char* name;
    const char* resourceName;
    DebugTransformationType transform;
    Render::DebugViewAspect aspect;
};

static const DebugHotkey DEBUG_HOTKEYS[] = {
    {Key::NUM_1, "Depth Target", "depth_target", DebugTransformationType::DepthRemap, Render::DebugViewAspect::Depth},
    {Key::NUM_2, "GBuffer Albedo", "gbuffer_two", DebugTransformationType::GBufferAlbedo, Render::DebugViewAspect::None},
    {Key::NUM_3, "GBuffer Normal", "gbuffer_one", DebugTransformationType::GBufferNormal, Render::DebugViewAspect::None},
    {Key::NUM_4, "GBuffer PBR", "gbuffer_one", DebugTransformationType::GBufferPBR, Render::DebugViewAspect::None},
    {Key::NUM_5, "GBuffer Motion Vectors", "gbuffer_one", DebugTransformationType::GBufferMotionVectors, Render::DebugViewAspect::None},
    {Key::NUM_6, "Motion Blur Tiled Max", "motion_blur_tiled_max", DebugTransformationType::None, Render::DebugViewAspect::None},
    {Key::NUM_7, "Motion Blur Neighbor Max", "motion_blur_tiled_neighbor_max", DebugTransformationType::None, Render::DebugViewAspect::None},
    {Key::NUM_8, "Motion Blur Output", "motion_blur_output", DebugTransformationType::None, Render::DebugViewAspect::None},
    {Key::NUM_9, "Empty (Depth Target)", "depth_target", DebugTransformationType::DepthRemap, Render::DebugViewAspect::Depth},
    {Key::NUM_0, "Stencil Target", "depth_target", DebugTransformationType::StencilRemap, Render::DebugViewAspect::Stencil},
};

static_assert(std::size(DEBUG_HOTKEYS) == 10);
} // Engine

#endif //WILL_ENGINE_DEBUG_HOTKEYS_H
