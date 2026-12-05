module material_opacity_common;

import model_interop;
import grating_common;

public static const float MATERIAL_OPACITY_UNBOUNDED = 1e30;

public static const float MATERIAL_SAMPLE_FILTER_WIDTH = 1.5;

/** A random point in the pixel's uv footprint, fresh each frame, so TAA resolves sub-pixel detail instead of point sampling it into moire. */
public float2 MaterialSampleOffset(float2 uvDdx, float2 uvDdy, float r0, float r1)
{
    return (uvDdx * (r0 - 0.5) + uvDdy * (r1 - 0.5)) * MATERIAL_SAMPLE_FILTER_WIDTH;
}

/** UV extent of a pixel along u and v. */
public float2 MaterialOpacityFootprint(float2 uvDdx, float2 uvDdy)
{
    return max(abs(uvDdx), abs(uvDdy));
}

/**
 * Keep every case small and closed-form: the heaviest sets the registers of each pass importing this (vis cutout, shadow depth, every RT pass).
 * @param footprint UV extent of the pixel along u and v, 0 for exact
 * @param originDistance object-space distance back to the ray origin
 */
public bool MaterialOpacityPasses(MaterialProperties m, float2 uv, float3 rayDir, float3 T, float3 B, float3 N, float2 footprint, float noise, float originDistance)
{
    switch (m.opacityType) {
        case MATERIAL_OPACITY_GRATING:
            return GratingOpacityPasses(LoadGrating(m), uv, rayDir, T, B, N, footprint, noise, originDistance);
        default:
            return true;
    }
}
