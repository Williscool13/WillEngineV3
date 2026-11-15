import common_interop;
import constants_interop;
import model_interop;
import instancing_interop;
import push_constant_interop;

import limits_declarations;
import bindless_declarations;

import shader_functions;
import model_common;

// Deformed variant of geometry_visibility_buffer.slang (its fragment entry is shared): world-space positions from the deformed vertex pool, no model matrix.

struct VertexOutput
{
    float4 position : SV_Position;
    nointerpolation uint64_t stableId : COLOR0;
    nointerpolation uint2 visibility : COLOR1; // .x = meshletIndex, .y = instanceIndex
    float clipDistance[1] : SV_ClipDistance;
};

struct PrimitiveOutput
{
     [[vk::location(0)]] uint primitiveID : SV_PrimitiveID;
};

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(MESH_SHADER_DISPATCH_X, 1, 1)]
void MeshGeometryVisibilityBufferDeformed(
    OutputVertices<VertexOutput, MESHLET_MAX_VERTICES> vertices,
    OutputIndices<uint3, MESHLET_MAX_TRIANGLES> triangles,
    OutputPrimitives<PrimitiveOutput, MESHLET_MAX_TRIANGLES> primitives,
    uint3 gid : SV_GroupID,
    uint3 gtid : SV_GroupThreadID,
    uniform VisibilityBufferAccumulatePushConstant pc)
{
    uint globalMeshletIndex = gid.x + gid.y * ((MAX_MESH_WORK_GROUP_COUNT_X / 2) + 1);

    if (globalMeshletIndex >= pc.compactedDispatchBuffer->regionArgs[pc.drawRegion].w) {
        SetMeshOutputCounts(0, 0);
        return;
    }

    CompactedMeshlet compacted = pc.visibleMeshlets[pc.compactedDispatchBuffer->regionBase[pc.drawRegion] + globalMeshletIndex];
    uint instanceIndex = compacted.instanceIndex;
    uint packedLocal = compacted.meshletIndexWithinLOD;
    uint meshletIndexWithinLOD = packedLocal & 0x3FFFFFFF;
    uint lod = packedLocal >> 30;

    Instance inst = pc.instanceBuffer[instanceIndex];
    Primitive prim = pc.primitiveBuffer[inst.primitiveIndex];
    DeformedGeometry deformed = pc.deformTable[inst.deformIndex];

    uint meshletIndex = prim.meshletOffset[lod] + meshletIndexWithinLOD;
    Meshlet meshlet = pc.meshletBuffer[meshletIndex];

    SetMeshOutputCounts(meshlet.meshletVertexCount, meshlet.meshletTriangleCount);

    uint32_t threadIndex = gtid.x;
    for (uint i = threadIndex; i < meshlet.meshletVertexCount; i += MESH_SHADER_DISPATCH_X) {
        uint localVertexIndex = pc.meshletVerticesBuffer[meshlet.meshletVertexOffset + i];
        float3 worldPos = DeformedPosition(LoadDeformedVertex(pc.deformVertices, deformed.vertexDelta, meshlet.vertexOffset + localVertexIndex));

        vertices[i].clipDistance[0] = dot(worldPos, pc.sceneData->clipPlane.xyz) + pc.sceneData->clipPlane.w;
        vertices[i].position = mul(pc.sceneData->viewProj, float4(worldPos, 1.0));
        vertices[i].stableId = inst.stableId;
        vertices[i].visibility = uint2(meshletIndex, instanceIndex);
    }

    for (uint i = threadIndex; i < meshlet.meshletTriangleCount; i += MESH_SHADER_DISPATCH_X) {
        uint packed = pc.meshletTrianglesBuffer[meshlet.meshletTriangleOffset + i];
        triangles[i] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
        primitives[i].primitiveID = i;
    }
}
