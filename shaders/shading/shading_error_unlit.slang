import common_interop;
import constants_interop;
import flags_interop;
import model_interop;
import instancing_interop;
import push_constant_interop;
import limits_declarations;
import bindless_declarations;
import shader_functions;
import visibility_shading_common;
import bucket_dispatch_common;

[shader("compute")]
[numthreads(16, 16, 1)]
void ComputeShadingErrorUnlit(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uniform VisibilityShadingPushConstant pc)
{
    uint2 pixel = BucketPixel(pc.tileListBuffer, pc.tileCapacity, pc.materialIndex, gid.x, gtid.xy);
    if (any(pixel >= pc.extents)) {
        return;
    }

    ReconstructedShadingData data = ReconstructShadingInputs(
        pixel, pc.extents,
        pc.visibilityBufferIndex,
        pc.materialIndex,
        pc.materialBuffer[pc.materialIndex].alphaProperties.z != 0.0,
        pc.instanceBuffer, pc.primitiveBuffer, pc.modelBuffer,
        pc.meshletBuffer, pc.meshletVerticesBuffer, pc.meshletTrianglesBuffer,
        pc.vertexPosBuffer, pc.vertexAttrBuffer,
        pc.deformTable, pc.deformVertices,
        pc.sceneData
    );
    if (!data.valid) {
        return;
    }
    ShadingInputs shadingInputs = data.shadingInputs;

    float2 uv = shadingInputs.interp.uv;
    float4 albedo = assetTextures[ERROR_IMAGE_BINDLESS_INDEX].SampleGrad(assetSamplers[ASSET_SAMPLER_NEAREST_BINDLESS_INDEX], uv, shadingInputs.uvDdx, shadingInputs.uvDdy);

    rdgStorageUInt4[pc.gbufferOneIndex][pixel] = uint4(
        PackNormalOct16(shadingInputs.interp.normalVS),
        PackMotionVectors(shadingInputs.velocity),
        PackPBR(1.0, 0.0, shadingInputs.interp.normalVS),
        GBUFFER1_LIT_BIT | ((data.instance.flags & INSTANCE_FLAG_MOTION_BLUR) == 0u ? GBUFFER1_NO_MOTION_BLUR_BIT : 0u)
        | ((data.instance.flags & INSTANCE_FLAG_CAMERA_MOTION_BLUR) == 0u ? GBUFFER1_NO_CAMERA_MOTION_BLUR_BIT : 0u) | PackViewZDelta(shadingInputs.viewZDelta)
    );
    rdgStorageUInt2[pc.gbufferTwoIndex][pixel] = uint2(PackAlbedoRGBA8(albedo), PackEmissiveRGBE(float3(0.0)));
}
