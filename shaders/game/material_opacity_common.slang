module material_opacity_common;

import model_interop;
import grating_common;
import chain_link_common;

public static const float MATERIAL_OPACITY_UNBOUNDED = 1e30;

public float2 MaterialOpacityFootprint(float2 uvDdx, float2 uvDdy)
{
    return max(abs(uvDdx), abs(uvDdy));
}

/**
 * Keep every case small and closed-form: the heaviest sets the registers of every pass importing this.
 * @param m
 * @param uv
 * @param rayDir
 * @param T
 * @param B
 * @param N
 * @param footprint UV extent of the pixel, 0 for exact
 * @param noise
 * @param originDistance object-space distance back to the ray origin
 */
public bool MaterialOpacityPasses(MaterialProperties m, float2 uv, float3 rayDir, float3 T, float3 B, float3 N, float2 footprint, float noise, float originDistance)
{
    switch (m.opacityType) {
        case MATERIAL_OPACITY_GRATING:
            return GratingOpacityPasses(LoadGrating(m), uv, rayDir, T, B, N, footprint, noise, originDistance);
        case MATERIAL_OPACITY_CHAIN_LINK:
            return ChainLinkOpacityPasses(LoadChainLink(m), uv, footprint, noise);
        default:
            return true;
    }
}
