//
// Created by William on 2025-12-15.
//


#ifndef WILLENGINEV3_MODEL_INTEROP_H
#define WILLENGINEV3_MODEL_INTEROP_H

#ifdef __SLANG__
import constants_interop;
#define SHADER_PUBLIC public
#define SHADER_CONST const static
#define SHADER_PTR(T) T*
#else
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <volk.h>
#include "constants_interop.h"

using uint = uint32_t;
using int32 = int32_t;
using uint32 = uint32_t;

using float2 = glm::vec2;
using float3 = glm::vec3;
using float4 = glm::vec4;

using int2 = glm::ivec2;
using int3 = glm::ivec3;
using int4 = glm::ivec4;

using uint2 = glm::uvec2;
using uint3 = glm::uvec3;
using uint4 = glm::uvec4;

using float2x2 = glm::mat2;
using float3x3 = glm::mat3;
using float4x4 = glm::mat4;

#define SHADER_PUBLIC
#define SHADER_CONST constexpr inline
#define SHADER_PTR(T) VkDeviceAddress
#endif // __SLANG__

SHADER_PUBLIC struct DebugVertex
{
    SHADER_PUBLIC float3 position;
    SHADER_PUBLIC float pad;
    SHADER_PUBLIC float4 color;
};

SHADER_PUBLIC struct DebugSolidTriangle
{
    SHADER_PUBLIC float3 a;
    SHADER_PUBLIC float padA;
    SHADER_PUBLIC float3 b;
    SHADER_PUBLIC float padB;
    SHADER_PUBLIC float3 c;
    SHADER_PUBLIC float padC;
    SHADER_PUBLIC float4 color;
};

SHADER_PUBLIC struct DebugLineSegment
{
    SHADER_PUBLIC float3 a;
    SHADER_PUBLIC float width;
    SHADER_PUBLIC float3 b;
    SHADER_PUBLIC float pad;
    SHADER_PUBLIC float4 color;
    /** The owner's stable id; 0 leaves the stable id target alone. */
    SHADER_PUBLIC uint32_t stableIdLo;
    SHADER_PUBLIC uint32_t stableIdHi;
    SHADER_PUBLIC uint32_t padD;
    SHADER_PUBLIC uint32_t padE;
};

SHADER_PUBLIC struct GPUDebugDrawArgs
{
    SHADER_PUBLIC uint32_t groupCountX;
    SHADER_PUBLIC uint32_t groupCountY;
    SHADER_PUBLIC uint32_t groupCountZ;
    SHADER_PUBLIC uint32_t segmentCount;
    SHADER_PUBLIC uint32_t capacity;
};

SHADER_PUBLIC struct GPUDebugSphereArgs
{
    SHADER_PUBLIC uint32_t vertexCount;
    SHADER_PUBLIC uint32_t instanceCount;
    SHADER_PUBLIC uint32_t firstVertex;
    SHADER_PUBLIC uint32_t firstInstance;
    SHADER_PUBLIC uint32_t capacity;
};

SHADER_PUBLIC struct DebugSphereInstance
{
    SHADER_PUBLIC float3 center;
    SHADER_PUBLIC float radius;
    SHADER_PUBLIC float4 shR; // L1 SH per channel, pre-scaled so shaded color = sh.x + dot(sh.yzw, normal)
    SHADER_PUBLIC float4 shG;
    SHADER_PUBLIC float4 shB;
};

SHADER_PUBLIC struct GPUDebugCubeArgs
{
    SHADER_PUBLIC uint32_t vertexCount;
    SHADER_PUBLIC uint32_t instanceCount;
    SHADER_PUBLIC uint32_t firstVertex;
    SHADER_PUBLIC uint32_t firstInstance;
    SHADER_PUBLIC uint32_t capacity;
};

SHADER_PUBLIC struct DebugCubeInstance
{
    SHADER_PUBLIC float3 center;
    SHADER_PUBLIC float halfExtent;
    SHADER_PUBLIC float4 color;
};


SHADER_PUBLIC struct VertexPosition
{
    SHADER_PUBLIC uint32_t pos0; // X, Y
    SHADER_PUBLIC uint32_t pos1; // Z, padding
};

SHADER_PUBLIC struct VertexAttribute
{
    SHADER_PUBLIC uint32_t normalOct; // snorm16: bits[15:0]=X, bits[31:16]=Y
    SHADER_PUBLIC uint32_t tangentOct; // snorm15: bits[14:0]=X, bits[29:15]=Y; bit[30]=sign(0=neg,1=pos)
    SHADER_PUBLIC uint32_t texcoord; // float16: bits[15:0]=U, bits[31:16]=V
    SHADER_PUBLIC uint32_t color; // unorm8: bits[7:0]=R, bits[15:8]=G, bits[23:16]=B, bits[31:24]=A
};

SHADER_PUBLIC struct Meshlet
{
    SHADER_PUBLIC float4 meshletBoundingSphere;

    SHADER_PUBLIC float3 coneApex;
    SHADER_PUBLIC float coneCutoff;

    SHADER_PUBLIC float3 coneAxis;
    SHADER_PUBLIC uint32_t vertexOffset;

    SHADER_PUBLIC uint32_t meshletVertexOffset;
    SHADER_PUBLIC uint32_t meshletTriangleOffset;
    SHADER_PUBLIC uint32_t meshletVertexCount;
    SHADER_PUBLIC uint32_t meshletTriangleCount;
};

SHADER_PUBLIC struct Primitive
{
    SHADER_PUBLIC int4 meshletOffset;
    SHADER_PUBLIC int4 meshletCount;
    SHADER_PUBLIC float4 boundingSphere; // {3} center, {1} radius
    SHADER_PUBLIC float3 boundingBoxMin;
    SHADER_PUBLIC uint32_t bHasTransparent;
    SHADER_PUBLIC float3 boundingBoxMax;
    SHADER_PUBLIC uint32_t indexOffset;
};

SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_BLOB_VEC4S = 8;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_BLOB_BYTES = MATERIAL_BLOB_VEC4S * 16;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_TYPE_NONE = 0;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_OPACITY_TEXTURE = 0;

SHADER_PUBLIC struct MaterialProperties
{
    SHADER_PUBLIC uint32_t shadingBucketIndex;
    SHADER_PUBLIC uint32_t lightingBucketIndex;
    SHADER_PUBLIC uint32_t uvMode; // MATERIAL_UV_*
    SHADER_PUBLIC uint32_t lightingFlags;

    // Base PBR properties
    SHADER_PUBLIC float4 colorFactor;
    SHADER_PUBLIC float4 metalRoughFactors; // x: metallic, y: roughness, z: pad, w: pad

    // Texture indices
    SHADER_PUBLIC int4 textureImageIndices; // x: color, y: metallic-rough, z: normal, w: emissive
    SHADER_PUBLIC int4 textureSamplerIndices; // x: color, y: metallic-rough, z: normal, w: emissive
    SHADER_PUBLIC int4 textureImageIndices2; // x: occlusion, y: packed NRM, z: pad, w: pad
    SHADER_PUBLIC int4 textureSamplerIndices2; // x: occlusion, y: packed NRM, z: pad, w: pad

    // UV transform properties (scale.xy, offset.xy for each texture type)
    SHADER_PUBLIC float4 colorUvTransform; // xy: scale, zw: offset
    SHADER_PUBLIC float4 metalRoughUvTransform;
    SHADER_PUBLIC float4 normalUvTransform;
    SHADER_PUBLIC float4 emissiveUvTransform;
    SHADER_PUBLIC float4 occlusionUvTransform;

    // Additional material properties
    SHADER_PUBLIC float4 emissiveFactor; // xyz: emissive color, w: emissive strength
    SHADER_PUBLIC float4 alphaProperties; // x: alpha cutoff, y: alpha mode, z: double sided, w: unlit
    SHADER_PUBLIC float4 physicalProperties; // x: IOR, y: dispersion, z: normal scale, w: occlusion strength

    SHADER_PUBLIC uint32_t materialType;
    SHADER_PUBLIC uint32_t opacityType;
    SHADER_PUBLIC uint32_t materialReserved0;
    SHADER_PUBLIC uint32_t materialReserved1;
    SHADER_PUBLIC uint4 blob[MATERIAL_BLOB_VEC4S];
};

#ifndef __SLANG__
static_assert(offsetof(MaterialProperties, blob) == 256 && sizeof(MaterialProperties) == 256 + MATERIAL_BLOB_BYTES);
#endif

// Matches Assets::MaterialType; alphaProperties.y
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_ALPHA_SOLID = 0;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_ALPHA_BLEND = 1;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_ALPHA_CUTOUT = 2;

// MaterialProperties.uvMode. TRIPLANAR projects object-space metres (entity scale kept) along the object axes; TRIPLANAR_WORLD projects world-space metres along the world axes.
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_UV_MESH = 0;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_UV_TRIPLANAR = 1;
SHADER_PUBLIC SHADER_CONST uint32_t MATERIAL_UV_TRIPLANAR_WORLD = 2;

SHADER_PUBLIC SHADER_CONST uint32_t DEAD_SLOT_PRIMITIVE_INDEX = 0xFFFFFFFFu;

SHADER_PUBLIC SHADER_CONST uint32_t MAX_INSTANCE_SLOTS = 1048576;

SHADER_PUBLIC SHADER_CONST uint32_t DEFORM_INDEX_NONE = 0xFFFFFFFFu;
SHADER_PUBLIC SHADER_CONST uint32_t MAX_DEFORM_SLOTS = 4096;
SHADER_PUBLIC SHADER_CONST uint32_t MAX_DEFORM_VERTICES = 1048576;
SHADER_PUBLIC SHADER_CONST uint32_t DEFORM_VERTEX_VERSIONS = 4;
SHADER_PUBLIC SHADER_CONST uint32_t MAX_DEFORM_POSE_JOINTS = 65536;

SHADER_PUBLIC struct DeformedVertex
{
    SHADER_PUBLIC float positionX;
    SHADER_PUBLIC float positionY;
    SHADER_PUBLIC float positionZ;
    SHADER_PUBLIC uint32_t normal; // VertexAttribute::normalOct layout
    SHADER_PUBLIC uint32_t tangent; // VertexAttribute::tangentOct layout, sign from the template
};

SHADER_PUBLIC struct DeformJoint
{
    SHADER_PUBLIC float4 position; // w: arc length from the first joint
    SHADER_PUBLIC float4 rotation; // quaternion xyzw, template +Y to the rope direction
};

SHADER_PUBLIC SHADER_CONST uint32_t DEFORMER_ROPE = 0;
SHADER_PUBLIC SHADER_CONST uint32_t DEFORMER_SKIN = 1;

/**
 * One deform slot's work for a frame: bend the template's rest-pose vertices by its pose into the pool at outputOffset.
 */
SHADER_PUBLIC struct DeformJob
{
    SHADER_PUBLIC uint32_t poseOffset;
    SHADER_PUBLIC uint32_t jointCount;
    SHADER_PUBLIC uint32_t templateVertexBase;
    SHADER_PUBLIC uint32_t vertexCount;
    SHADER_PUBLIC uint32_t outputOffset;
    SHADER_PUBLIC float radius;
    SHADER_PUBLIC uint32_t deformer;
    SHADER_PUBLIC uint32_t skinOffset;
    SHADER_PUBLIC uint32_t skinInfluences;
    SHADER_PUBLIC uint32_t _pad0;
    SHADER_PUBLIC uint32_t _pad1;
    SHADER_PUBLIC uint32_t _pad2;
    // Template position quantization box (xyz)
    SHADER_PUBLIC float4 templateBoundsMin;
    SHADER_PUBLIC float4 templateBoundsExtent;
};

/**
 * A deform slot's current and previous pose in the deformed vertex pool..
 */
SHADER_PUBLIC struct DeformedGeometry
{
    SHADER_PUBLIC int32_t vertexDelta;
    SHADER_PUBLIC int32_t prevVertexDelta;
    SHADER_PUBLIC SHADER_PTR(DeformedVertex) vertices;
    SHADER_PUBLIC float4 boundingSphere;
    SHADER_PUBLIC float3 boundingBoxMin;
    SHADER_PUBLIC uint32_t lod;
    SHADER_PUBLIC float3 boundingBoxMax;
    // The drawn LOD's triangle list, indices local to the template
    SHADER_PUBLIC uint32_t indexOffset;
    SHADER_PUBLIC uint32_t templateVertexBase;
    SHADER_PUBLIC uint32_t _pad0;
    SHADER_PUBLIC uint32_t _pad1;
    SHADER_PUBLIC uint32_t _pad2;
};

/**
 * triangleCount 0 releases the slot's BLAS.
 */
SHADER_PUBLIC struct DeformBlasBuild
{
    SHADER_PUBLIC uint32_t slot;
    SHADER_PUBLIC uint32_t vertexOffset;
    SHADER_PUBLIC uint32_t vertexCount;
    SHADER_PUBLIC uint32_t indexOffset;
    SHADER_PUBLIC uint32_t triangleCount;
};

SHADER_PUBLIC struct Instance
{
    SHADER_PUBLIC uint32_t primitiveIndex;
    SHADER_PUBLIC uint32_t modelIndex;
    SHADER_PUBLIC uint32_t materialIndex;
    SHADER_PUBLIC uint32_t flags;
    SHADER_PUBLIC uint64_t stableId;
    // Index into LightData.lights for an instance that is a light's representative emissive mesh
    SHADER_PUBLIC uint32_t lightIndex;
    // Base index into LightData.lights of this instance's emissive-triangle lights (+PrimitiveIndex())
    SHADER_PUBLIC uint32_t emissiveTriLightBase;
    SHADER_PUBLIC uint64_t blasDeviceAddress;
    // DeformedGeometry row, or DEFORM_INDEX_NONE for static geometry
    SHADER_PUBLIC uint32_t deformIndex;
    SHADER_PUBLIC uint32_t _pad0;
};

/**  VkAccelerationStructureInstanceKHR */
SHADER_PUBLIC struct AccelerationStructureInstance
{
    SHADER_PUBLIC float4 transformRow0;
    SHADER_PUBLIC float4 transformRow1;
    SHADER_PUBLIC float4 transformRow2;
    SHADER_PUBLIC uint32_t instanceCustomIndexAndMask;
    SHADER_PUBLIC uint32_t sbtOffsetAndFlags;
    SHADER_PUBLIC uint64_t accelerationStructureReference;
};

// VkGeometryInstanceFlagBitsKHR
SHADER_PUBLIC SHADER_CONST uint32_t GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE = 0x1u;
SHADER_PUBLIC SHADER_CONST uint32_t GEOMETRY_INSTANCE_FORCE_NO_OPAQUE = 0x8u;

SHADER_PUBLIC struct Model
{
    SHADER_PUBLIC float4x4 modelMatrix;
    SHADER_PUBLIC float4x4 prevModelMatrix;
};

// xDispatch is the tile count (bounds pass appends), y = z = 1
SHADER_PUBLIC struct BucketDispatchParameters
{
    SHADER_PUBLIC uint32_t xDispatch;
    SHADER_PUBLIC uint32_t yDispatch;
    SHADER_PUBLIC uint32_t zDispatch;
    SHADER_PUBLIC uint32_t bucketIndex;
};

#endif // WILLENGINEV3_MODEL_INTEROP_H
