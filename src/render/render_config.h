//
// Created by William on 2025-12-12.
//

#ifndef WILL_ENGINE_VK_CONSTANTS_H
#define WILL_ENGINE_VK_CONSTANTS_H
#include <cstdint>

#include "core/string_id.h"
#include "core/containers/array.h"
#include "shaders/lights_interop.h"
#include "shaders/model_interop.h"
#include "shaders/reflection_probe_interop.h"
#include "shaders/restir_interop.h"

namespace Render
{
inline constexpr int32_t RDG_PHYSICAL_RESOURCE_UNUSED_THRESHOLD = 1024; // in ticks
inline constexpr int32_t RDG_MAX_TEXTURES = 2048;
inline constexpr int32_t RDG_MAX_BUFFERS = 2048;

/** WDEBUG: record every frame which logical resources each physical holds, by queue, wave and pass, and dump the last RDG_TRACE_FRAMES on device lost. */
inline constexpr bool RDG_TRACE_ALIASING = true;
inline constexpr uint32_t RDG_TRACE_FRAMES = 8;
inline constexpr uint32_t RDG_TRACE_MAX_RESOURCES = 1024;

inline constexpr int32_t RDG_MAX_SAMPLED_TEXTURES = 512;
inline constexpr int32_t RDG_MAX_SAMPLED_FLOAT2 = 256;
inline constexpr int32_t RDG_MAX_SAMPLED_FLOAT = 256;
inline constexpr int32_t RDG_MAX_SAMPLED_UINT4 = 64;
inline constexpr int32_t RDG_MAX_SAMPLED_UINT2 = 64;
inline constexpr int32_t RDG_MAX_SAMPLED_UINT = 64;
inline constexpr int32_t RDG_MAX_MULTISAMPLED_IMAGE = 4;
inline constexpr int32_t RDG_MAX_MULTISAMPLED_UINT_IMAGE = 4;
inline constexpr int32_t RDG_MAX_STORAGE_FLOAT4 = 512;
inline constexpr int32_t RDG_MAX_STORAGE_FLOAT2 = 256;
inline constexpr int32_t RDG_MAX_STORAGE_FLOAT = 256;
inline constexpr int32_t RDG_MAX_STORAGE_UINT4 = 64;
inline constexpr int32_t RDG_MAX_STORAGE_UINT2 = 64;
inline constexpr int32_t RDG_MAX_STORAGE_UINT = 64;
inline constexpr int32_t RDG_MAX_SAMPLED_3D_FLOAT4 = 16;
inline constexpr int32_t RDG_MAX_STORAGE_3D_FLOAT4 = 32;
inline constexpr int32_t RDG_MAX_TLAS = 64;

inline const StringID SCENE_DATA_BUFFER = "scene_data"_sid;
/** Lit scene before fog and overlays */
inline const StringID LIT_COLOR_HISTORY = "lit_color_history"_sid;
/** Current frame after fog, before overlays */
inline const StringID LIT_COLOR_PREOVERLAY = "lit_color_preoverlay"_sid;
inline const StringID LIGHT_DATA_BUFFER = "light_data"_sid;
inline const StringID EMISSIVE_TRI_WORK_BUFFER = "emissive_tri_work"_sid;
inline const StringID REFLECTION_PROBE_BUFFER = "reflection_probes"_sid;
inline const StringID GEOMETRY_PRIMITIVE_BUFFER = "primitive_buffer"_sid;
inline const StringID GEOMETRY_MODEL_BUFFER = "model_buffer"_sid;
inline const StringID GEOMETRY_INSTANCE_BUFFER = "main_instance_buffer"_sid;
inline const StringID GEOMETRY_VERTEX_POSITION_BUFFER = "vertex_position_buffer"_sid;
inline const StringID GEOMETRY_VERTEX_ATTRIBUTE_BUFFER = "vertex_attribute_buffer"_sid;
inline const StringID GEOMETRY_SKIN_BUFFER = "skin_buffer"_sid;
inline const StringID GEOMETRY_INDEX_BUFFER = "index_buffer"_sid;
inline const StringID GEOMETRY_MESHLET_VERTEX_BUFFER = "meshlet_vertex_buffer"_sid;
inline const StringID GEOMETRY_MESHLET_TRIANGLE_BUFFER = "meshlet_triangle_buffer"_sid;
inline const StringID GEOMETRY_MESHLET_BUFFER = "meshlet_buffer"_sid;
inline const StringID GEOMETRY_MATERIAL_BUFFER = "material_buffer"_sid;
inline const StringID GEOMETRY_DEFORM_TABLE_BUFFER = "deform_table_buffer"_sid;
inline const StringID GEOMETRY_DEFORM_POSE_BUFFER = "deform_pose_buffer"_sid;
inline const StringID GEOMETRY_DEFORM_JOB_BUFFER = "deform_job_buffer"_sid;
inline const StringID GEOMETRY_DEFORM_VERTEX_POOL = "deform_vertex_pool"_sid;
inline const StringID GEOMETRY_DEFORM_BLAS_BUFFER = "deform_blas_buffer"_sid;
inline const StringID GEOMETRY_DEFORM_BLAS_ADDRESS_BUFFER = "deform_blas_address_buffer"_sid;

inline const StringID SPRITE_BUFFER = "sprite_buffer"_sid;

inline const StringID TEXT_GLYPH_QUAD_BUFFER = "text_glyph_quad_buffer"_sid;
inline const StringID UI_GLYPH_QUAD_BUFFER = "ui_glyph_quad_buffer"_sid;
inline const StringID TEXT_INSTANCE_BUFFER = "text_instance_buffer"_sid;
inline const StringID TEXT_MATERIAL_BUFFER = "text_material_buffer"_sid;
inline const StringID FONT_CURVE_BUFFER = "font_curve_buffer"_sid;

inline const StringID SHADING_DISPATCH_BUCKETING_BUFFER = "shading_bucketing_buffer"_sid;
inline const StringID LIGHTING_DISPATCH_BUCKETING_BUFFER = "lighting_bucketing_buffer"_sid;
inline const StringID SHADING_TILE_LIST_BUFFER = "shading_tile_list_buffer"_sid;
inline const StringID LIGHTING_TILE_LIST_BUFFER = "lighting_tile_list_buffer"_sid;
inline const StringID BUCKET_TILE_BITS_BUFFER = "bucket_tile_bits_buffer"_sid;
inline const StringID BUCKET_DEBUG_TARGET = "bucket_debug_target"_sid;

inline constexpr uint32_t BucketTileCapacity(uint32_t width, uint32_t height)
{
    return ((width + BUCKET_TILE_SIZE - 1) / BUCKET_TILE_SIZE) * ((height + BUCKET_TILE_SIZE - 1) / BUCKET_TILE_SIZE);
}

inline const StringID RT_TLAS_INSTANCE_BUFFER = "rt_tlas_instance_buffer"_sid;
inline const StringID RT_TLAS_BUFFER = "rt_tlas_buffer"_sid;
inline const StringID RT_TLAS_SCRATCH_BUFFER = "rt_tlas_scratch_buffer"_sid;
inline const StringID RT_DEFORM_BLAS_SCRATCH_BUFFER = "rt_deform_blas_scratch_buffer"_sid;

inline const StringID GPU_DEBUG_ARGS_BUFFER = "gpu_debug_args"_sid;
inline const StringID GPU_DEBUG_SEGMENT_BUFFER = "gpu_debug_segments"_sid;
inline constexpr uint32_t GPU_DEBUG_MAX_SEGMENTS = 262144;
inline const StringID GPU_DEBUG_SPHERE_ARGS_BUFFER = "gpu_debug_sphere_args"_sid;
inline const StringID GPU_DEBUG_SPHERE_INSTANCE_BUFFER = "gpu_debug_sphere_instances"_sid;
inline constexpr uint32_t GPU_DEBUG_MAX_SPHERES = 65536;
inline constexpr uint32_t GPU_DEBUG_SPHERE_VERTEX_COUNT = 16 * 32 * 6;
inline const StringID GPU_DEBUG_CUBE_ARGS_BUFFER = "gpu_debug_cube_args"_sid;
inline const StringID GPU_DEBUG_CUBE_INSTANCE_BUFFER = "gpu_debug_cube_instances"_sid;
inline constexpr uint32_t GPU_DEBUG_MAX_CUBES = 131072;
inline constexpr uint32_t GPU_DEBUG_CUBE_VERTEX_COUNT = 6 * 6;

inline constexpr int32_t RDG_MAX_MIP_LEVELS = 12;
inline constexpr int32_t RDG_MAX_PASSES = 512;
inline constexpr int32_t RDG_DEFAULT_UPLOAD_LINEAR_ALLOCATOR_SIZE = 1 * 1024 * 1024; // 1MB base (doubles as needed)
// Uses of one frame-in-flight arena whose peak stayed under a quarter of its size before it shrinks
inline constexpr uint32_t RDG_UPLOAD_ARENA_SHRINK_USES = 256;

inline constexpr int32_t BINDLESS_MODEL_BUFFER_COUNT = 16384;
inline constexpr int32_t BINDLESS_MODEL_BUFFER_SIZE = sizeof(Model) * BINDLESS_MODEL_BUFFER_COUNT;
inline constexpr int32_t BINDLESS_INSTANCE_BUFFER_COUNT = 131072;
inline constexpr int32_t BINDLESS_INSTANCE_BUFFER_SIZE = sizeof(Instance) * BINDLESS_INSTANCE_BUFFER_COUNT;
inline constexpr int32_t BINDLESS_MATERIAL_BUFFER_COUNT = MAX_SHADE_BUCKETS;
inline constexpr int32_t BINDLESS_MATERIAL_BUFFER_SIZE = sizeof(MaterialProperties) * BINDLESS_MATERIAL_BUFFER_COUNT;

inline constexpr int32_t MEGA_VERTEX_POSITION_BUFFER_SIZE = sizeof(VertexPosition) * 4194302; // 4M verts
inline constexpr int32_t MEGA_VERTEX_ATTRIBUTE_BUFFER_SIZE = sizeof(VertexAttribute) * 4194302; // 4M verts
inline constexpr int32_t MEGA_INDEX_BUFFER_SIZE = sizeof(uint32_t) * 33554432; // 32M indices (128MB)
inline constexpr int32_t MEGA_BLAS_BUFFER_SIZE = 1 << 29; // 512MB for BLAS storage
inline constexpr int32_t DEFORM_BLAS_BUFFER_SIZE = 1 << 27; // 128MB
inline constexpr int32_t MEGA_PRIMITIVE_BUFFER_COUNT = 65536; // Important for instancing - it's 256x256
inline constexpr int32_t MEGA_PRIMITIVE_BUFFER_SIZE = sizeof(Primitive) * MEGA_PRIMITIVE_BUFFER_COUNT;

inline constexpr int32_t VIEW_COUNT = 1;
inline constexpr uint32_t CULL_FREEZE_SCENE_DATA_INDEX = VIEW_COUNT;
inline constexpr int32_t SCENE_DATA_BUFFER_SIZE = sizeof(SceneData) * (VIEW_COUNT + 1);
inline constexpr int32_t LIGHT_DATA_BUFFER_SIZE = sizeof(LightData) * VIEW_COUNT;
inline constexpr int32_t REFLECTION_PROBE_BUFFER_SIZE = sizeof(ReflectionProbeGPU) * MAX_REFLECTION_PROBES;

inline constexpr int32_t MEGA_MESHLET_VERTEX_BUFFER_SIZE = 1 << 27; // 64MB indices
inline constexpr int32_t MEGA_MESHLET_TRIANGLE_BUFFER_SIZE = 1 << 27; // 64MB triangles
inline constexpr int32_t MEGA_MESHLET_BUFFER_SIZE = 1 << 24; // 2MB meshlets
inline constexpr int32_t MEGA_FONT_CURVE_BUFFER_SIZE = 1 << 25; // 32MB Slug curve texels (ASCII fonts ~1-2MB each)
inline constexpr int32_t MEGA_SKIN_BUFFER_SIZE = 8 * (1 << 20); // 8MB
inline constexpr int32_t DEFORM_TABLE_BUFFER_SIZE = sizeof(DeformedGeometry) * MAX_DEFORM_SLOTS;
inline constexpr int32_t DEFORM_VERTEX_POOL_SIZE = sizeof(DeformedVertex) * MAX_DEFORM_VERTICES; // 20MB

inline constexpr int32_t BINDLESS_COMBINED_IMAGE_SAMPLER_COUNT = 1;
inline constexpr int32_t BINDLESS_STORAGE_IMAGE_COUNT = 128;
inline constexpr int32_t BINDLESS_SAMPLER_COUNT = 128;
inline constexpr int32_t BINDLESS_SAMPLED_IMAGE_COUNT = 4096;
inline constexpr int32_t BINDLESS_SAMPLED_CUBEMAP_COUNT = 128;
inline constexpr int32_t BINDLESS_SAMPLED_TEXTURE_ARRAY_COUNT = 256;

// inline constexpr DXGI_FORMAT ENVIRONMENT_MAP_TARGET_FORMAT = DXGI_FORMAT_BC6H_UF16;


inline constexpr int32_t POST_PROCESS_LUMINANCE_BUFFER_SIZE = sizeof(uint32_t) * POST_PROCESS_LUMINANCE_DISPATCH_X * POST_PROCESS_LUMINANCE_DISPATCH_Y;

inline constexpr uint32_t HALTON_SEQUENCE_COUNT = 16;


struct HaltonSample
{
    float x, y;
};

// Units are pixels; one pixel is 2/extent in NDC, so the projection offset is sample * 2 / renderExtent.
inline constexpr Core::Array<HaltonSample, HALTON_SEQUENCE_COUNT> HALTON_SEQUENCE{
    HaltonSample{0.02929688f, -0.12962963f},
    {-0.22070312f, 0.20370370f},
    {0.27929688f, -0.35185185f},
    {-0.34570312f, -0.01851852f},
    {0.15429688f, 0.31481481f},
    {-0.09570312f, -0.24074074f},
    {0.40429688f, 0.09259259f},
    {-0.40820312f, 0.42592593f},
    {0.09179688f, -0.42592593f},
    {-0.15820312f, -0.09259259f},
    {0.34179688f, 0.24074074f},
    {-0.28320312f, -0.31481481f},
    {0.21679688f, 0.01851852f},
    {-0.03320312f, 0.35185185f},
    {0.46679688f, -0.20370370f},
    {-0.43945312f, 0.12962963f},
};


} // Render

#endif //WILL_ENGINE_VK_CONSTANTS_H
