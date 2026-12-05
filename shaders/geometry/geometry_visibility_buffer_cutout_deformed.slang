import common_interop;
import constants_interop;
import model_interop;
import instancing_interop;
import push_constant_interop;

import limits_declarations;
import bindless_declarations;

import shader_functions;
import material_uv_common;
import model_common;

struct VertexOutputCutout
{
    float4 position : SV_Position;
    nointerpolation uint64_t stableId : COLOR0;
    nointerpolation uint2 visibility : COLOR1; // .x = meshletIndex, .y = instanceIndex
    float2 uv : COLOR2;
    float alphaScale : COLOR3; // colorFactor.a * vertexColor.a
    nointerpolation uint2 alphaTexture : COLOR4; // .x = image index (0xFFFFFFFF = none), .y = sampler index
    nointerpolation float alphaCutoff : COLOR5;
    nointerpolation uint64_t material : COLOR6;
    nointerpolation uint2 opacity : COLOR7;
    float3 rayDir : COLOR8;
    float4 tangent : COLOR9;
    float3 normal : COLOR10;
    float clipDistance[1] : SV_ClipDistance;
};

struct PrimitiveOutput
{
     [[vk::location(0)]] uint primitiveID : SV_PrimitiveID;
};

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(MESH_SHADER_DISPATCH_X, 1, 1)]
void MeshGeometryVisibilityBufferCutoutDeformed(
    OutputVertices<VertexOutputCutout, MESHLET_MAX_VERTICES> vertices,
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
    MaterialProperties material = pc.materialBuffer[inst.materialIndex];

    uint meshletIndex = prim.meshletOffset[lod] + meshletIndexWithinLOD;
    Meshlet meshlet = pc.meshletBuffer[meshletIndex];

    SetMeshOutputCounts(meshlet.meshletVertexCount, meshlet.meshletTriangleCount);

    uint alphaImageIndex = material.textureImageIndices.x >= 0 ? uint(material.textureImageIndices.x) : 0xFFFFFFFF;
    uint alphaSamplerIndex = material.textureSamplerIndices.x >= 0 ? uint(material.textureSamplerIndices.x) : 0;
    float4x4 modelMatrix = LoadModel(pc.modelBuffer, inst, pc.sceneData->modelCopy).modelMatrix;
    float3x3 model3 = (float3x3)modelMatrix;
    float3x3 normalMatrix = Adjugate(model3);
    uint64_t materialAddress = (uint64_t)(pc.materialBuffer + inst.materialIndex);
    uint frameSeed = asuint(pc.sceneData->jitter.x) ^ (asuint(pc.sceneData->jitter.y) * 0x9E3779B9u);

    uint32_t threadIndex = gtid.x;
    for (uint i = threadIndex; i < meshlet.meshletVertexCount; i += MESH_SHADER_DISPATCH_X) {
        uint vertexIndex = meshlet.vertexOffset + pc.meshletVerticesBuffer[meshlet.meshletVertexOffset + i];
        DeformedVertex deformedVertex = LoadDeformedVertex(pc.deformVertices, deformed.vertexDelta, vertexIndex);
        VertexAttribute attr = DeformedAttribute(pc.vertexAttrBuffer[vertexIndex], deformedVertex);
        float3 worldPos = mul(modelMatrix, float4(DeformedPosition(deformedVertex), 1.0)).xyz;

        vertices[i].clipDistance[0] = dot(worldPos, pc.sceneData->clipPlane.xyz) + pc.sceneData->clipPlane.w;
        vertices[i].position = mul(pc.sceneData->viewProj, float4(worldPos, 1.0));
        vertices[i].stableId = inst.stableId;
        vertices[i].visibility = uint2(meshletIndex, instanceIndex);
        vertices[i].uv = MaterialBaseUV(material, DecodeUV(attr), modelMatrix, worldPos, DecodeNormal(attr)) * material.colorUvTransform.xy + material.colorUvTransform.zw;
        vertices[i].alphaScale = material.colorFactor.a * DecodeColor(attr).a;
        vertices[i].alphaTexture = uint2(alphaImageIndex, alphaSamplerIndex);
        vertices[i].alphaCutoff = material.alphaProperties.x;
        vertices[i].material = materialAddress;
        vertices[i].opacity = uint2(material.opacityType, frameSeed);
        vertices[i].rayDir = worldPos - pc.sceneData->cameraWorldPos.xyz;
        vertices[i].tangent = float4(mul(model3, DecodeTangent(attr)), DecodeTangentSign(attr));
        vertices[i].normal = mul(normalMatrix, DecodeNormal(attr));
    }

    for (uint i = threadIndex; i < meshlet.meshletTriangleCount; i += MESH_SHADER_DISPATCH_X) {
        uint packed = pc.meshletTrianglesBuffer[meshlet.meshletTriangleOffset + i];
        triangles[i] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
        primitives[i].primitiveID = i;
    }
}
