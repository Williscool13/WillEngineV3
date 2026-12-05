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
import grating_common;
import material_opacity_common;

[shader("compute")]
[numthreads(16, 16, 1)]
void ComputeShadingGratingLit(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uniform VisibilityShadingPushConstant pc)
{
    uint2 pixel = BucketPixel(pc.tileListBuffer, pc.tileCapacity, pc.materialIndex, gid.x, gtid.xy);
    if (any(pixel >= pc.extents)) {
        return;
    }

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
    GratingParams g = LoadGrating(material);

    float3 N = normalize(si.interp.normalVS);
    float3 T = normalize(si.interp.tangentVS - N * dot(N, si.interp.tangentVS));
    float3 B = cross(N, T) * si.interp.tangentSign;
    float2 uv = si.interp.uv * material.colorUvTransform.xy + material.colorUvTransform.zw;
    float2 footprint = MaterialOpacityFootprint(si.uvDdx, si.uvDdy) * abs(material.colorUvTransform.xy);
    float3 rayDir = normalize(si.posVS);
    float3 dir = GratingDirection(rayDir, T, B, N);
    GratingHit hit = TraceGrating(g, uv, dir);
    float3 facingTS = float3(0.0, 0.0, dir.z < 0.0 ? 1.0 : -1.0);

    // Visibility samples off the pixel centre: retrace just inside the nearest slab
    if (!hit.Hit()) {
        float2 pitch = float2(g.barPitch, g.rodPitch);
        float2 halfWidth = 0.5 * float2(g.barWidth, g.rodWidth);
        float2 local = uv - pitch * round(uv / pitch);
        float2 gap = float2(halfWidth.x > 0.0 ? abs(local.x) - halfWidth.x : GRATING_MISS, halfWidth.y > 0.0 ? abs(local.y) - halfWidth.y : GRATING_MISS);
        float2 step = (gap + 0.5 * halfWidth) * float2(local.x < 0.0 ? 1.0 : -1.0, local.y < 0.0 ? 1.0 : -1.0);
        uv += gap.x <= gap.y ? float2(step.x, 0.0) : float2(0.0, step.y);
        hit = TraceGrating(g, uv, dir);
    }

    bool bBar = hit.Hit() ? hit.tBar <= hit.tRod : abs(dir.x) > abs(dir.y);
    float dc = bBar ? dir.x : dir.y;
    float3 sideTS = bBar ? float3(dc < 0.0 ? 1.0 : -1.0, 0.0, 0.0) : float3(0.0, dc < 0.0 ? 1.0 : -1.0, 0.0);
    float3 normalTS = sideTS;
    float depth = 0.5;
    float top = 0.0;
    float random = 0.5;
    if (hit.Hit()) {
        GratingSurface surface = ShadeGratingHit(g, uv, dir, hit, footprint);
        normalTS = surface.normalTS;
        depth = hit.depth;
        top = surface.top;
        random = surface.random;
    }

    // Sub-pixel slabs: visible-area mean of the faces, normal spread folded into roughness
    float width = bBar ? g.barWidth : g.rodWidth;
    float slope = (bBar ? g.barHeight : g.rodHeight) * abs(dc / dir.z);
    float filter = saturate(2.0 * (bBar ? footprint.x : footprint.y) / max(width, 1e-6) - 0.5);
    float topShare = width / max(width + slope, 1e-6);
    float3 meanNormal = facingTS * topShare + sideTS * (1.0 - topShare);
    float meanLength = max(length(meanNormal), 1e-4);
    normalTS = normalize(lerp(normalTS, meanNormal / meanLength, filter));
    depth = lerp(depth, 0.5 * (1.0 - topShare), filter);
    top = lerp(top, topShare, filter);
    random = lerp(random, 0.5, filter);

    float3 shadingNormal = normalize(normalTS.x * T - normalTS.y * B + normalTS.z * N);
    float3 geometricNormal = facingTS.z * N;

    float jitter = (random * 2.0 - 1.0) * g.variation;
    float4 albedo = g.color * si.interp.color;
    albedo.rgb *= (1.0 + jitter) * lerp(1.0, 1.0 - g.cavity, depth * (1.0 - top));
    albedo.rgb = lerp(albedo.rgb, min(albedo.rgb * 2.5, 1.0), g.wear * top);
    float roughness = saturate(g.roughness * (1.0 - 0.5 * g.wear * top) + 0.5 * jitter * g.roughness);
    roughness = sqrt(saturate(roughness * roughness + filter * (1.0 - meanLength) / meanLength));

    if (hit.Hit()) {
        float3 scale = ModelScale(data.model.modelMatrix);
        float metresPerUV = g.metresPerUV * (scale.x + scale.y + scale.z) / 3.0;
        // Filtered slabs shadow from the facing plane so sub-pixel sides cannot shadow each other
        float tFacing = dir.z < 0.0 ? 0.0 : -max(g.barHeight, g.rodHeight) / dir.z;
        float3 hitOffsetVS = rayDir * (lerp(hit.t, tFacing, filter) * metresPerUV);
        data.shadowOriginOffsetWS += mul((float3x3)pc.sceneData->invView, hitOffsetVS);
    }

    uint4 gbufferOne = uint4(
        PackNormalOct16(shadingNormal),
        PackMotionVectors(si.velocity),
        PackPBR(roughness, g.metallic, geometricNormal),
        GBUFFER1_LIT_BIT | ((data.instance.flags & INSTANCE_FLAG_MOTION_BLUR) == 0u ? GBUFFER1_NO_MOTION_BLUR_BIT : 0u)
        | ((data.instance.flags & INSTANCE_FLAG_CAMERA_MOTION_BLUR) == 0u ? GBUFFER1_NO_CAMERA_MOTION_BLUR_BIT : 0u)
        | material.lightingFlags | PackViewZDelta(si.viewZDelta)
    );
    rdgStorageUInt4[pc.gbufferOneIndex][pixel] = gbufferOne;
    rdgStorageUInt2[pc.gbufferTwoIndex][pixel] = uint2(PackAlbedoRGBA8(albedo), PackEmissiveRGBE(float3(0.0)));
    rdgStorageFloat4[pc.shadowOriginOffsetIndex][pixel] = float4(data.shadowOriginOffsetWS, 0.0);
}
