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
import material_uv_common;
import chain_link_common;
import material_opacity_common;

[shader("compute")]
[numthreads(16, 16, 1)]
void ComputeShadingChainLinkLit(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uniform VisibilityShadingPushConstant pc)
{
    uint2 pixel = BucketPixel(pc.tileListBuffer, pc.tileCapacity, pc.materialIndex, gid.x, gtid.xy);
    if (any(pixel >= pc.extents)) {
        return;
    }

    // Solid wires: the back keeps T and B, only N turns
    ReconstructedShadingData data = ReconstructShadingInputs(
        pixel, pc.extents,
        pc.visibilityBufferIndex,
        pc.materialIndex,
        false,
        pc.instanceBuffer, pc.primitiveBuffer, pc.modelBuffer,
        pc.meshletBuffer, pc.meshletVerticesBuffer, pc.meshletTrianglesBuffer,
        pc.vertexPosBuffer, pc.vertexAttrBuffer,
        pc.deformTable, pc.deformVertices,
        pc.sceneData
    );
    if (!data.valid) {
        return;
    }
    ShadingInputs si = data.shadingInputs;
    MaterialProperties material = pc.materialBuffer[pc.materialIndex];
    ChainLinkParams c = LoadChainLink(material);

    float3 N = normalize(si.interp.normalVS);
    float3 T = normalize(si.interp.tangentVS - N * dot(N, si.interp.tangentVS));
    float3 B = cross(N, T) * si.interp.tangentSign;
    bool bBack = dot(N, si.posVS) > 0.0;
    N = bBack ? -N : N;
    float2 uv = si.interp.uv * material.colorUvTransform.xy + material.colorUvTransform.zw;
    float2 footprint = ChainLinkFootprint(MaterialOpacityFootprint(si.uvDdx, si.uvDdy) * abs(material.colorUvTransform.xy));

    float filter;
    ChainLinkSurface surface = ShadeChainLink(c, uv, footprint, bBack, filter);
    const float MEAN_LENGTH = 0.785398;

    float jitter = (surface.random * 2.0 - 1.0) * c.variation;
    float4 albedo = c.color * si.interp.color;
    albedo.rgb *= (1.0 + jitter) * (1.0 - 0.5 * surface.crook);
    float roughness = saturate(c.roughness + 0.5 * jitter * c.roughness);
    roughness = sqrt(saturate(roughness * roughness + filter * (1.0 - MEAN_LENGTH) / MEAN_LENGTH));
    float3 normalTS = surface.normalTS;

    float3 shadingNormal = normalize(normalTS.x * T - normalTS.y * B + normalTS.z * N);

    uint4 gbufferOne = uint4(
        PackNormalOct16(shadingNormal),
        PackMotionVectors(si.velocity),
        PackPBR(roughness, c.metallic, N),
        GBUFFER1_LIT_BIT | ((data.instance.flags & INSTANCE_FLAG_MOTION_BLUR) == 0u ? GBUFFER1_NO_MOTION_BLUR_BIT : 0u)
        | ((data.instance.flags & INSTANCE_FLAG_CAMERA_MOTION_BLUR) == 0u ? GBUFFER1_NO_CAMERA_MOTION_BLUR_BIT : 0u)
        | material.lightingFlags | PackViewZDelta(si.viewZDelta)
    );
    rdgStorageUInt4[pc.gbufferOneIndex][pixel] = gbufferOne;
    rdgStorageUInt2[pc.gbufferTwoIndex][pixel] = uint2(PackAlbedoRGBA8(albedo), PackEmissiveRGBE(float3(0.0)));
    rdgStorageFloat4[pc.shadowOriginOffsetIndex][pixel] = float4(data.shadowOriginOffsetWS, 0.0);
}
