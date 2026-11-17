module hit_shading_common;

import common_interop;
import model_interop;
import push_constant_interop;
import lights_interop;
import ddgi_common;
import instance_mask_interop;
import bindless_declarations;
import shader_functions;
import packing_functions;
import pbr_functions;
import punctual_lighting_common;
import binning_common;
import random_common;
import shader_constants;
import constants_interop;
import radiance_cache_interop;
import radiance_cache_hash_common;
import reflection_probe_interop;
import reflection_probe_common;
import reflection_interop;
import rt_alpha_test_common;
import material_uv_common;
import model_common;

public static const float HIT_SHADING_TEXTURE_LOD = 3.0;

public uint DDGITlasIndex(DDGIProbeTracePushConstant pc)
{
    return pc.tlasSkyProbes & 0xFFu;
}

public int DDGISkyboxIndex(DDGIProbeTracePushConstant pc)
{
    return int((pc.tlasSkyProbes >> 8u) & 0xFFu) - 1;
}

public uint DDGIReflectionProbeCount(DDGIProbeTracePushConstant pc)
{
    return pc.tlasSkyProbes >> 16u;
}

static float3 DecodeHitNormalImpl(Primitive* primitiveBuffer, uint32_t* indexBuffer, VertexAttribute* vertexAttrBuffer, Model* modelBuffer, DeformedGeometry* deformTable, uint modelCopy, Instance instance, uint triangleIndex,
                                  float2 barycentrics, bool bMirror)
{
    Primitive primitive = primitiveBuffer[instance.primitiveIndex];
    uint firstIndex = HitFirstIndex(primitive, deformTable, instance, triangleIndex);
    VertexAttribute a0 = HitAttribute(vertexAttrBuffer, deformTable, instance, indexBuffer[firstIndex + 0]);
    VertexAttribute a1 = HitAttribute(vertexAttrBuffer, deformTable, instance, indexBuffer[firstIndex + 1]);
    VertexAttribute a2 = HitAttribute(vertexAttrBuffer, deformTable, instance, indexBuffer[firstIndex + 2]);
    float3 bary = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    float3 normalOS = normalize(bary.x * DecodeNormal(a0) + bary.y * DecodeNormal(a1) + bary.z * DecodeNormal(a2));
    Model model = LoadModel(modelBuffer, instance, modelCopy);
    return normalize(mul(Adjugate((float3x3)model.modelMatrix), normalOS)) * (bMirror ? -1.0 : 1.0);
}

public float3 DecodeHitNormal(DDGIProbeTracePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, bool bMirror)
{
    return DecodeHitNormalImpl(pc.primitiveBuffer, pc.indexBuffer, pc.vertexAttrBuffer, pc.modelBuffer, pc.deformTable, pc.sceneData->modelCopy, instance, triangleIndex, barycentrics, bMirror);
}

public float3 DecodeHitNormal(ReflectionShadePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, bool bMirror)
{
    return DecodeHitNormalImpl(pc.primitiveBuffer, pc.indexBuffer, pc.vertexAttrBuffer, pc.modelBuffer, pc.deformTable, pc.sceneData->modelCopy, instance, triangleIndex, barycentrics, bMirror);
}

public float3 DecodeHitDiffuseEmissive(DDGIProbeTracePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, float3 worldPosition, out float3 emissive)
{
    Primitive primitive = pc.primitiveBuffer[instance.primitiveIndex];
    uint firstIndex = HitFirstIndex(primitive, pc.deformTable, instance, triangleIndex);
    VertexAttribute a0 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 0]);
    VertexAttribute a1 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 1]);
    VertexAttribute a2 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 2]);
    float3 bary = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    float4 vertexColor = bary.x * DecodeColor(a0) + bary.y * DecodeColor(a1) + bary.z * DecodeColor(a2);

    MaterialProperties material = pc.materialBuffer[instance.materialIndex];
    float3 normalOS = bary.x * DecodeNormal(a0) + bary.y * DecodeNormal(a1) + bary.z * DecodeNormal(a2);
    float2 uv = MaterialBaseUV(material, bary.x * DecodeUV(a0) + bary.y * DecodeUV(a1) + bary.z * DecodeUV(a2), LoadModel(pc.modelBuffer, instance, pc.sceneData->modelCopy).modelMatrix, worldPosition, normalOS);
    float4 albedo = material.colorFactor * vertexColor;
    if (material.textureImageIndices.x >= 0) {
        float2 colorUV = uv * material.colorUvTransform.xy + material.colorUvTransform.zw;
        albedo *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.x)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.x)], colorUV, HIT_SHADING_TEXTURE_LOD);
    }
    emissive = float3(0.0);
    if (instance.lightIndex == 0xFFFFFFFF) {
        emissive = material.emissiveFactor.rgb * material.emissiveFactor.w;
        if (material.textureImageIndices.w >= 0) {
            float2 emissiveUV = uv * material.emissiveUvTransform.xy + material.emissiveUvTransform.zw;
            emissive *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.w)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.w)], emissiveUV, HIT_SHADING_TEXTURE_LOD).rgb;
        }
    }
    float metallic;
    float mrRoughness;
    SampleMetalRoughLod(material, uv, HIT_SHADING_TEXTURE_LOD, metallic, mrRoughness);
    return albedo.rgb * (1.0 - metallic);
}

public bool IsTwoSidedBackHit(MaterialProperties* materialBuffer, Instance instance, bool bFrontFace)
{
    return !bFrontFace && materialBuffer[instance.materialIndex].alphaProperties.z != 0.0;
}

public bool IsTwoSidedBackHit(ReflectionShadePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, float3 rayDirection)
{
    if (pc.materialBuffer[instance.materialIndex].alphaProperties.z == 0.0) {
        return false;
    }
    Primitive primitive = pc.primitiveBuffer[instance.primitiveIndex];
    uint firstIndex = HitFirstIndex(primitive, pc.deformTable, instance, triangleIndex);
    float3 p0 = HitPosition(pc.vertexPosBuffer, primitive, pc.deformTable, instance, pc.indexBuffer[firstIndex + 0]);
    float3 p1 = HitPosition(pc.vertexPosBuffer, primitive, pc.deformTable, instance, pc.indexBuffer[firstIndex + 1]);
    float3 p2 = HitPosition(pc.vertexPosBuffer, primitive, pc.deformTable, instance, pc.indexBuffer[firstIndex + 2]);
    Model model = LoadModel(pc.modelBuffer, instance, pc.sceneData->modelCopy);
    float3 faceN = mul(Adjugate((float3x3)model.modelMatrix), cross(p1 - p0, p2 - p0));
    float3 vertexN = DecodeHitNormalImpl(pc.primitiveBuffer, pc.indexBuffer, pc.vertexAttrBuffer, pc.modelBuffer, pc.deformTable, pc.sceneData->modelCopy, instance, triangleIndex, barycentrics, false);
    return dot(faceN, vertexN) * dot(faceN, rayDirection) > 0.0;
}

static float3 ShadeSelectedLocalLight(LightInfo light, uint tlasIndex, float3 worldPosition, float3 N, float3 V, float NoV, float3 diffuseColor, float roughness, inout uint rng)
{
    float u1 = HashStep(rng);
    float u2 = HashStep(rng);
    float3 lightSamplePos;
    float lightArea;
    if (light.type == LIGHT_TYPE_SPHERE) {
        float radius = light.right.w;
        float z = 1.0 - 2.0 * u1;
        float rr = sqrt(max(1.0 - z * z, 0.0));
        float phi = 2.0 * PI * u2;
        lightSamplePos = light.position.xyz + radius * float3(rr * cos(phi), rr * sin(phi), z);
        lightArea = 4.0 * PI * radius * radius;
    } else {
        lightArea = SampleEmitterArea(light.position.xyz, light.normal.xyz, light.right.xyz, light.up.xyz, light.right.w, light.up.w, light.type == LIGHT_TYPE_DISK, light.position.w, worldPosition, u1, u2, lightSamplePos);
    }

    float3 toLight = lightSamplePos - worldPosition;
    float lightDist = max(length(toLight), 1e-5);
    float3 L = toLight / lightDist;
    float cosShade = dot(N, L);
    float cosLight = light.type == LIGHT_TYPE_SPHERE
        ? max(dot(normalize(lightSamplePos - light.position.xyz), -L), 0.0)
        : max(dot(-light.normal.xyz, L), 0.0);
    float atten = LightRangeCull(lightDist, light.range) * LightConeFalloff(cosLight, light.normal.w, light.position.w) * LightFalloffScale(lightDist, light.falloffBias);
    if (cosShade <= 0.0 || cosLight <= 0.0 || atten <= 0.0 || lightArea <= 0.0) {
        return float3(0.0);
    }

    float3 rayOrigin = OffsetHitRayOrigin(worldPosition, N);
    float3 toLightShadow = lightSamplePos - rayOrigin;
    float shadowDist = length(toLightShadow);

    RayDesc shadowRay;
    shadowRay.Origin = rayOrigin;
    shadowRay.Direction = toLightShadow / shadowDist;
    shadowRay.TMin = 0.0;
    shadowRay.TMax = shadowDist - max(0.002, shadowDist * 0.005);

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> shadow;
    shadow.TraceRayInline(rdgAccelerationStructures[tlasIndex], 0, INSTANCE_MASK_OCCLUDER, shadowRay);
    shadow.Proceed();
    if (shadow.CommittedStatus() != COMMITTED_NOTHING) {
        return float3(0.0);
    }

    return diffuseColor * Diffuse_OrenNayar(cosShade, NoV, L, V, roughness) * cosShade * LightGeometryTerm(cosLight, lightDist)
        * light.intensity * light.coneScale * UnpackUnorm4x8(light.packedColor).rgb * atten * lightArea;
}

/**
 * RIS over the analytic lights binned into this cell, diffuse only, sampleCount independent one-sample estimates averaged.
 * @param rngSeed salted per shade event; the caller's sun samples use a different stream.
 * @param sampleCount clamped to [1, RADIANCE_CACHE_NEE_SAMPLES].
 */
static float3 ShadeLocalLightsRIS(WorldGridPunctualLights worldGridLights, LightData* lightData, uint tlasIndex, float3 worldPosition, float3 N, float3 V, float NoV, float3 albedo, float3 diffuseColor, float metallic, float roughness, uint rngSeed, uint sampleCount)
{
    WorldGridKey key = WorldGridResolveCell(worldPosition, worldGridLights.camPos);
    uint2 gridEntry = worldGridLights.grid[key.cellIndex];
    if (gridEntry.y == 0u) {
        return float3(0.0);
    }
    sampleCount = clamp(sampleCount, 1u, RADIANCE_CACHE_NEE_SAMPLES);

    float4x4 view = worldGridLights.view;
    float3 viewPos = mul(view, float4(worldPosition, 1.0)).xyz;
    float3 viewN = normalize(mul((float3x3)view, N));
    float3 viewV = normalize(mul((float3x3)view, V));
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    uint rng = rngSeed ^ 0xA511E9B3u;
    float wSum = 0.0;
    float selectedWeight[RADIANCE_CACHE_NEE_SAMPLES];
    uint selectedLight[RADIANCE_CACHE_NEE_SAMPLES];
    for (uint s = 0u; s < RADIANCE_CACHE_NEE_SAMPLES; s++) {
        selectedWeight[s] = 0.0;
        selectedLight[s] = 0u;
    }
    for (uint j = 0; j < gridEntry.y; j++) {
        uint lightIndex = worldGridLights.indexList[gridEntry.x + j];
        PunctualLight punctual = DegenerateLight(lightData->lights[lightIndex], view);
        float weight = Luma(ShadePunctualDiffuse(punctual, viewN, viewV, viewPos, albedo, metallic, roughness, F0));
        if (!(weight > 0.0)) {
            continue;
        }
        wSum += weight;
        for (uint s = 0u; s < sampleCount; s++) {
            if (HashStep(rng) * wSum < weight) {
                selectedWeight[s] = weight;
                selectedLight[s] = lightIndex;
            }
        }
    }

    float3 sum = float3(0.0);
    for (uint s = 0u; s < sampleCount; s++) {
        if (selectedWeight[s] > 0.0) {
            sum += ShadeSelectedLocalLight(lightData->lights[selectedLight[s]], tlasIndex, worldPosition, N, V, NoV, diffuseColor, roughness, rng) * (wSum / selectedWeight[s]);
        }
    }
    return sum / float(sampleCount);
}

/** Keep matched to ShadeRadianceCacheCell so cache-miss fallbacks agree with the cells they stand in for. */
public float3 ShadeProbeRayHitNEE(DDGIProbeTracePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, bool bMirror, float3 worldPosition, float3 rayDirection, uint rngSeed)
{
    Primitive primitive = pc.primitiveBuffer[instance.primitiveIndex];

    uint firstIndex = HitFirstIndex(primitive, pc.deformTable, instance, triangleIndex);
    VertexAttribute a0 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 0]);
    VertexAttribute a1 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 1]);
    VertexAttribute a2 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 2]);

    float3 bary = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    float3 normalOS = normalize(bary.x * DecodeNormal(a0) + bary.y * DecodeNormal(a1) + bary.z * DecodeNormal(a2));
    float2 uv = bary.x * DecodeUV(a0) + bary.y * DecodeUV(a1) + bary.z * DecodeUV(a2);
    float4 vertexColor = bary.x * DecodeColor(a0) + bary.y * DecodeColor(a1) + bary.z * DecodeColor(a2);

    Model model = LoadModel(pc.modelBuffer, instance, pc.sceneData->modelCopy);
    float3 N = normalize(mul(Adjugate((float3x3)model.modelMatrix), normalOS)) * (bMirror ? -1.0 : 1.0);

    MaterialProperties material = pc.materialBuffer[instance.materialIndex];
    uv = MaterialBaseUV(material, uv, model.modelMatrix, worldPosition, normalOS);
    float4 albedo = material.colorFactor * vertexColor;
    if (material.textureImageIndices.x >= 0) {
        float2 colorUV = uv * material.colorUvTransform.xy + material.colorUvTransform.zw;
        albedo *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.x)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.x)], colorUV, HIT_SHADING_TEXTURE_LOD);
    }
    float3 emissive = material.emissiveFactor.rgb * material.emissiveFactor.w;
    if (material.textureImageIndices.w >= 0) {
        float2 emissiveUV = uv * material.emissiveUvTransform.xy + material.emissiveUvTransform.zw;
        emissive *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.w)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.w)], emissiveUV, HIT_SHADING_TEXTURE_LOD).rgb;
    }
    float metallic;
    float mrRoughness;
    SampleMetalRoughLod(material, uv, HIT_SHADING_TEXTURE_LOD, metallic, mrRoughness);
    float3 diffuseColor = albedo.rgb * (1.0 - metallic);
    float roughness = max(mrRoughness, MIN_ROUGHNESS);
    float3 V = -rayDirection;
    float NoV = max(dot(N, V), 0.0);

    if (instance.lightIndex != 0xFFFFFFFF) {
        emissive = float3(0.0);
    }

    float3 radiance = emissive;
    DirectionalLightData sun = pc.lightData->directionalLight;
    if (sun.directionIntensity.w > 0.0) {
        float3 L = normalize(-sun.directionIntensity.xyz);
        float NoL = dot(N, L);
        if (NoL > 0.0) {
            RayDesc shadowRay;
            shadowRay.Origin = OffsetHitRayOrigin(worldPosition, N);
            shadowRay.Direction = L;
            shadowRay.TMin = 0.0;
            shadowRay.TMax = 10000.0;

            RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> shadow;
            shadow.TraceRayInline(rdgAccelerationStructures[DDGITlasIndex(pc)], 0, INSTANCE_MASK_SUN_OCCLUDER, shadowRay);
            shadow.Proceed();
            if (shadow.CommittedStatus() == COMMITTED_NOTHING) {
                radiance += diffuseColor * Diffuse_OrenNayar(NoL, NoV, L, V, roughness) * NoL * sun.directionIntensity.w * UnpackUnorm4x8(sun.packedColor).rgb;
            }
        }
    }

    if (pc.worldGridBuffer != nullptr) {
        WorldGridPunctualLights worldGridLights;
        worldGridLights.view = pc.sceneData[0].view;
        worldGridLights.camPos = pc.sceneData[0].cameraWorldPos.xyz;
        worldGridLights.grid = pc.worldGridBuffer;
        worldGridLights.indexList = pc.worldGridIndexList;
        radiance += ShadeLocalLightsRIS(worldGridLights, pc.lightData, DDGITlasIndex(pc), worldPosition, N, V, NoV, albedo.rgb, diffuseColor, metallic, roughness, rngSeed, 1u);
    }

    float3 indirectDiffuse = float3(0.0);
    if (DDGISkyboxIndex(pc) >= 0) {
        indirectDiffuse = DiffuseIrradiance(assetCubemaps[DDGISkyboxIndex(pc)], assetSamplers[ASSET_SAMPLER_LINEAR_BINDLESS_INDEX], N) * pc.iblIntensity;
    }
    float giW = 0.0;
    if ((pc.previousBaseCellZFlags & (1u << 16u)) != 0u) {
        float edgeFade;
        float4 gi = DDGISampleIrradianceCascaded(worldPosition, N, rayDirection, pc.previousCascades, 0.0, edgeFade);
        indirectDiffuse = gi.rgb * pc.bounceIntensity * gi.w + indirectDiffuse * (1.0 - max(gi.w, edgeFade));
        giW = gi.w;
    }
    if (DDGIReflectionProbeCount(pc) > 0u) {
        ReflectionProbeBlend probeBlend = PickReflectionProbeBinned(worldPosition, pc.reflectionProbes, DDGIReflectionProbeCount(pc), pc.worldGridProbeGrid, pc.sceneData[0].cameraWorldPos.xyz);
        if (probeBlend.indexA >= 0) {
            float3 probeIrr = SampleReflectionProbeIrradianceBlended(probeBlend, pc.reflectionProbes, N);
            indirectDiffuse = lerp(indirectDiffuse, probeIrr, probeBlend.coverage * (1.0 - giW));
        }
    }
    radiance += diffuseColor * OrenNayarDirectionalAlbedo(NoV, roughness) * indirectDiffuse;
    return radiance;
}

struct HitShadowCandidates
{
    float3 contribution[REFLECTION_HIT_SHADOW_RAYS];
    float3 direction[REFLECTION_HIT_SHADOW_RAYS];
    float tMax[REFLECTION_HIT_SHADOW_RAYS];
    float luma[REFLECTION_HIT_SHADOW_RAYS];
    uint count;

    [mutating] void Push(uint capacity, float3 c, float3 d, float t)
    {
        float l = Luma(c);
        if (capacity == 0u || l <= 0.0) {
            return;
        }
        if (count < capacity) {
            count++;
        } else if (l <= luma[capacity - 1]) {
            return;
        }
        uint i = count - 1;
        while (i > 0u && luma[i - 1] < l) {
            contribution[i] = contribution[i - 1];
            direction[i] = direction[i - 1];
            tMax[i] = tMax[i - 1];
            luma[i] = luma[i - 1];
            i--;
        }
        contribution[i] = c;
        direction[i] = d;
        tMax[i] = t;
        luma[i] = l;
    }
};

public float3 ShadeReflectionRayHit(ReflectionShadePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, bool bMirror, float3 worldPosition, float3 rayDirection, uint rngSeed, WorldGridPunctualLights worldGridLights, float maxBias, float3 cameraWorldPos)
{
    Primitive primitive = pc.primitiveBuffer[instance.primitiveIndex];

    uint firstIndex = HitFirstIndex(primitive, pc.deformTable, instance, triangleIndex);
    VertexAttribute a0 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 0]);
    VertexAttribute a1 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 1]);
    VertexAttribute a2 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 2]);

    float3 bary = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    float3 normalOS = normalize(bary.x * DecodeNormal(a0) + bary.y * DecodeNormal(a1) + bary.z * DecodeNormal(a2));
    float2 uv = bary.x * DecodeUV(a0) + bary.y * DecodeUV(a1) + bary.z * DecodeUV(a2);
    float4 vertexColor = bary.x * DecodeColor(a0) + bary.y * DecodeColor(a1) + bary.z * DecodeColor(a2);

    Model model = LoadModel(pc.modelBuffer, instance, pc.sceneData->modelCopy);
    float3 N = normalize(mul(Adjugate((float3x3)model.modelMatrix), normalOS)) * (bMirror ? -1.0 : 1.0);

    MaterialProperties material = pc.materialBuffer[instance.materialIndex];
    uv = MaterialBaseUV(material, uv, model.modelMatrix, worldPosition, normalOS);
    float4 albedo = material.colorFactor * vertexColor;
    if (material.textureImageIndices.x >= 0) {
        float2 colorUV = uv * material.colorUvTransform.xy + material.colorUvTransform.zw;
        albedo *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.x)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.x)], colorUV, pc.hitTextureLod);
    }
    float3 emissive = material.emissiveFactor.rgb * material.emissiveFactor.w;
    if (material.textureImageIndices.w >= 0) {
        float2 emissiveUV = uv * material.emissiveUvTransform.xy + material.emissiveUvTransform.zw;
        emissive *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.w)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.w)], emissiveUV, pc.hitTextureLod).rgb;
    }
    float metallic;
    float mrRoughness;
    SampleMetalRoughLod(material, uv, pc.hitTextureLod, metallic, mrRoughness);
    float3 diffuseColor = albedo.rgb * (1.0 - metallic);
    float roughness = max(mrRoughness, MIN_ROUGHNESS);
    float3 V = -rayDirection;
    float NoV = max(dot(N, V), 0.0);

    float3 radiance = emissive;
    float3 shadowOrigin = OffsetHitRayOrigin(worldPosition, N);
    RTAlphaTestBuffers alphaBuffers = { pc.instanceBuffer, pc.primitiveBuffer, pc.materialBuffer, pc.indexBuffer, pc.vertexAttrBuffer };
    uint shadowRayFlags = pc.bAlphaTest != 0u ? 0u : RAY_FLAG_FORCE_OPAQUE;

    DirectionalLightData sun = pc.lightData->directionalLight;
    if (sun.directionIntensity.w > 0.0 && pc.sunMode != REFLECTION_SUN_ALWAYS_UNLIT) {
        float3 L = normalize(-sun.directionIntensity.xyz);
        float NoL = dot(N, L);
        if (NoL > 0.0) {
            bool bVisible = true;
            if (pc.sunMode == REFLECTION_SUN_SHADOW_RAY) {
                RayDesc shadowRay;
                shadowRay.Origin = shadowOrigin;
                shadowRay.Direction = L;
                shadowRay.TMin = 0.0;
                shadowRay.TMax = 10000.0;

                RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> shadow;
                shadow.TraceRayInline(rdgAccelerationStructures[pc.tlasIndex], shadowRayFlags, INSTANCE_MASK_SUN_OCCLUDER, shadowRay);
                RTProceedAlphaTested(shadow, alphaBuffers);
                bVisible = shadow.CommittedStatus() == COMMITTED_NOTHING;
            }
            if (bVisible) {
                radiance += diffuseColor * Diffuse_OrenNayar(NoL, NoV, L, V, roughness) * NoL * sun.directionIntensity.w * UnpackUnorm4x8(sun.packedColor).rgb;
            }
        }
    }

    uint shadowRayBudget = pc.tlasIndex != ~0u ? REFLECTION_HIT_SHADOW_RAYS : 0u;
    HitShadowCandidates candidates;
    candidates.count = 0u;
    if (worldGridLights.grid != nullptr) {
        WorldGridKey key = WorldGridResolveCell(worldPosition, worldGridLights.camPos);
        uint2 gridEntry = worldGridLights.grid[key.cellIndex];
        float3 viewPos = mul(worldGridLights.view, float4(worldPosition, 1.0)).xyz;
        float3 viewN = normalize(mul((float3x3)worldGridLights.view, N));
        float3 viewV = normalize(mul((float3x3)worldGridLights.view, V));
        float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo.rgb, metallic);
        for (uint j = 0; j < gridEntry.y; j++) {
            uint lightIndex = worldGridLights.indexList[gridEntry.x + j];
            LightInfo light = pc.lightData->lights[lightIndex];
            PunctualLight punctual = DegenerateLight(light, worldGridLights.view);
            float3 contribution = ShadePunctual(punctual, viewN, viewV, viewPos, albedo.rgb, metallic, roughness, F0);
            radiance += contribution;
            float3 toLight = light.position.xyz - shadowOrigin;
            float lightDist = max(length(toLight), 1e-5);
            candidates.Push(shadowRayBudget, contribution, toLight / lightDist, lightDist - max(0.002, lightDist * 0.005));
        }
    }

    for (uint i = 0; i < candidates.count; i++) {
        RayDesc shadowRay;
        shadowRay.Origin = shadowOrigin;
        shadowRay.Direction = candidates.direction[i];
        shadowRay.TMin = 0.0;
        shadowRay.TMax = candidates.tMax[i];

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> shadow;
        shadow.TraceRayInline(rdgAccelerationStructures[pc.tlasIndex], shadowRayFlags, INSTANCE_MASK_OCCLUDER, shadowRay);
        RTProceedAlphaTested(shadow, alphaBuffers);
        if (shadow.CommittedStatus() != COMMITTED_NOTHING) {
            radiance -= candidates.contribution[i];
        }
    }

    float4 gi = float4(0.0);
    if (pc.bDDGIApply != 0u) {
        gi = DDGISampleIrradianceCascaded(worldPosition, N, rayDirection, pc.ddgiCascades, maxBias);
        radiance += diffuseColor * OrenNayarDirectionalAlbedo(NoV, roughness) * gi.rgb;
    }

    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo.rgb, metallic);
    float3 R = reflect(rayDirection, N);
    float2 envBRDF = assetTextures[BRDF_LUT_BINDLESS_INDEX].SampleLevel(assetSamplers[ASSET_SAMPLER_LINEAR_BINDLESS_INDEX], float2(NoV, roughness), 0).rg;
    float3 F = F_SCHLICK_ROUGHNESS(NoV, F0, roughness);
    float3 specRadiance = float3(0.0);
    if (pc.skyboxIndex >= 0) {
        specRadiance = assetCubemaps[pc.skyboxIndex].SampleLevel(assetSamplers[ASSET_SAMPLER_LINEAR_BINDLESS_INDEX], CubemapDirection(R), sqrt(roughness) * float(ENVIRONMENT_MAP_SPECULAR_MIPS - 1)).rgb * pc.iblIntensity;
        if (pc.bDDGIApply != 0u) {
            // Must match remodulate's GI_SKY_SPECULAR_OCCLUSION.
            float3 skyIrradiance = DiffuseIrradiance(assetCubemaps[pc.skyboxIndex], assetSamplers[ASSET_SAMPLER_LINEAR_BINDLESS_INDEX], N) * pc.iblIntensity;
            float3 indirectDiffuse = gi.rgb * gi.w + skyIrradiance * (1.0 - gi.w);
            specRadiance *= saturate(Luma(indirectDiffuse) / max(Luma(skyIrradiance), 1e-4));
        }
    }
    if (pc.reflectionProbeCount > 0u) {
        ReflectionProbeBlend probeBlend = PickReflectionProbeBinned(worldPosition, pc.reflectionProbes, pc.reflectionProbeCount, pc.worldGridProbeGrid, cameraWorldPos);
        if (probeBlend.indexA >= 0) {
            float3 probeRadiance = SampleReflectionProbeSpecularBlended(probeBlend, pc.reflectionProbes, worldPosition, R, roughness);
            specRadiance = lerp(specRadiance, probeRadiance, probeBlend.coverage);
        }
    }
    radiance += specRadiance * (F * envBRDF.x + envBRDF.y);
    return radiance;
}


static float3 SampleSunConeDirection(float3 toLight, float angularRadius, float u1, float u2)
{
    float cosThetaMax = cos(angularRadius);
    float cosTheta = lerp(1.0, cosThetaMax, u1);
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    float phi = 6.28318530718 * u2;

    float3 w = toLight;
    float3 up = abs(w.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 t = normalize(cross(up, w));
    float3 b = cross(w, t);
    return normalize(sinTheta * cos(phi) * t + sinTheta * sin(phi) * b + cosTheta * w);
}

// V = N since the cell is read back from every direction. Excludes own emission.
public float3 ShadeRadianceCacheCell(RadianceCacheShadePushConstant pc, Instance instance, uint triangleIndex, float2 barycentrics, bool bMirror, uint rngSeed)
{
    Primitive primitive = pc.primitiveBuffer[instance.primitiveIndex];

    uint firstIndex = HitFirstIndex(primitive, pc.deformTable, instance, triangleIndex);
    VertexAttribute a0 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 0]);
    VertexAttribute a1 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 1]);
    VertexAttribute a2 = HitAttribute(pc.vertexAttrBuffer, pc.deformTable, instance, pc.indexBuffer[firstIndex + 2]);

    float3 bary = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    float3 normalOS = normalize(bary.x * DecodeNormal(a0) + bary.y * DecodeNormal(a1) + bary.z * DecodeNormal(a2));
    float2 uv = bary.x * DecodeUV(a0) + bary.y * DecodeUV(a1) + bary.z * DecodeUV(a2);
    float4 vertexColor = bary.x * DecodeColor(a0) + bary.y * DecodeColor(a1) + bary.z * DecodeColor(a2);

    Model model = LoadModel(pc.modelBuffer, instance, pc.sceneData->modelCopy);
    float3 N = normalize(mul(Adjugate((float3x3)model.modelMatrix), normalOS)) * (bMirror ? -1.0 : 1.0);

    float3 objectPosition = bary.x * HitPosition(pc.vertexPosBuffer, primitive, pc.deformTable, instance, pc.indexBuffer[firstIndex + 0]) +
                            bary.y * HitPosition(pc.vertexPosBuffer, primitive, pc.deformTable, instance, pc.indexBuffer[firstIndex + 1]) +
                            bary.z * HitPosition(pc.vertexPosBuffer, primitive, pc.deformTable, instance, pc.indexBuffer[firstIndex + 2]);
    float3 worldPosition = mul(model.modelMatrix, float4(objectPosition, 1.0)).xyz;

    MaterialProperties material = pc.materialBuffer[instance.materialIndex];
    uv = MaterialBaseUV(material, uv, model.modelMatrix, worldPosition, normalOS);
    float4 albedo = material.colorFactor * vertexColor;
    if (material.textureImageIndices.x >= 0) {
        float2 colorUV = uv * material.colorUvTransform.xy + material.colorUvTransform.zw;
        albedo *= assetTextures[NonUniformResourceIndex(material.textureImageIndices.x)].SampleLevel(assetSamplers[NonUniformResourceIndex(material.textureSamplerIndices.x)], colorUV, HIT_SHADING_TEXTURE_LOD);
    }
    float metallic;
    float mrRoughness;
    SampleMetalRoughLod(material, uv, HIT_SHADING_TEXTURE_LOD, metallic, mrRoughness);
    float roughness = max(mrRoughness, MIN_ROUGHNESS);
    float3 V = N;
    float NoV = 1.0;
    float3 radiance = float3(0.0);
    DirectionalLightData sun = pc.lightData->directionalLight;
    if (sun.directionIntensity.w > 0.0) {
        float3 L = normalize(-sun.directionIntensity.xyz);
        float NoL = dot(N, L);
        if (NoL > 0.0) {
            uint sampleCount = sun.angularRadius > 0.0 ? RADIANCE_CACHE_NEE_SAMPLES : 1u;
            float sunVisibility = 0.0;
            for (uint s = 0u; s < sampleCount; s++) {
                uint rng = rngSeed ^ (s * 0x9E3779B9u);
                float u1 = HashStep(rng);
                float u2 = HashStep(rng);

                RayDesc shadowRay;
                shadowRay.Origin = OffsetHitRayOrigin(worldPosition, N);
                shadowRay.Direction = SampleSunConeDirection(L, sun.angularRadius, u1, u2);
                shadowRay.TMin = 0.0;
                shadowRay.TMax = 10000.0;

                RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> shadow;
                shadow.TraceRayInline(rdgAccelerationStructures[pc.tlasIndex], 0, INSTANCE_MASK_SUN_OCCLUDER, shadowRay);
                shadow.Proceed();
                if (shadow.CommittedStatus() == COMMITTED_NOTHING) {
                    sunVisibility += 1.0;
                }
            }
            sunVisibility /= float(sampleCount);
            if (sunVisibility > 0.0) {
                radiance += sunVisibility * Diffuse_OrenNayar(NoL, NoV, L, V, roughness) * NoL * sun.directionIntensity.w * UnpackUnorm4x8(sun.packedColor).rgb;
            }
        }
    }

    if (pc.worldGridBuffer != nullptr) {
        WorldGridPunctualLights worldGridLights;
        worldGridLights.view = pc.sceneData[pc.sceneDataIndex].view;
        worldGridLights.camPos = pc.sceneData[pc.sceneDataIndex].cameraWorldPos.xyz;
        worldGridLights.grid = pc.worldGridBuffer;
        worldGridLights.indexList = pc.worldGridIndexList;
        radiance += ShadeLocalLightsRIS(worldGridLights, pc.lightData, pc.tlasIndex, worldPosition, N, V, NoV, albedo.rgb, float3(1.0), metallic, roughness, rngSeed, RADIANCE_CACHE_NEE_SAMPLES);
    }

    float3 indirectDiffuse = float3(0.0);
    if (pc.skyboxIndex >= 0) {
        indirectDiffuse = DiffuseIrradiance(assetCubemaps[pc.skyboxIndex], assetSamplers[ASSET_SAMPLER_LINEAR_BINDLESS_INDEX], N) * pc.iblIntensity;
    }
    float giW = 0.0;
    if (pc.bFeedbackValid != 0) {
        float edgeFade;
        float4 gi = DDGISampleIrradianceCascaded(worldPosition, N, -N, pc.previousCascades, 0.0, edgeFade);
        indirectDiffuse = gi.rgb * pc.bounceIntensity * gi.w + indirectDiffuse * (1.0 - max(gi.w, edgeFade));
        giW = gi.w;
    }
    if (pc.reflectionProbeCount > 0u) {
        ReflectionProbeBlend probeBlend = PickReflectionProbeBinned(worldPosition, pc.reflectionProbes, pc.reflectionProbeCount, pc.worldGridProbeGrid, pc.sceneData[pc.sceneDataIndex].cameraWorldPos.xyz);
        if (probeBlend.indexA >= 0) {
            float3 probeIrr = SampleReflectionProbeIrradianceBlended(probeBlend, pc.reflectionProbes, N);
            indirectDiffuse = lerp(indirectDiffuse, probeIrr, probeBlend.coverage * (1.0 - giW));
        }
    }
    radiance += OrenNayarDirectionalAlbedo(NoV, roughness) * indirectDiffuse;
    return radiance;
}
