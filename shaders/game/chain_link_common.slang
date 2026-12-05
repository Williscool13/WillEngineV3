module chain_link_common;

import model_interop;
import coverage_common;

public static const uint MATERIAL_OPACITY_CHAIN_LINK = 2;

static const float INV_SQRT2 = 0.70710678;

// Ballance::ChainLinkMaterial. One diamond per UV tile, wires along u + v = k and u - v = k.
public struct ChainLinkParams
{
    public float4 color;
    public float metallic;
    public float roughness;
    public float wireRadius;
    public float weave;
    public float variation;
    public float metresPerUV;
}

public ChainLinkParams LoadChainLink(MaterialProperties m)
{
    ChainLinkParams c;
    c.color = asfloat(m.blob[0]);
    c.metallic = asfloat(m.blob[1].x);
    c.roughness = asfloat(m.blob[1].y);
    c.wireRadius = clamp(asfloat(m.blob[1].z), 0.0, 0.25 * INV_SQRT2);
    c.weave = asfloat(m.blob[1].w);
    c.variation = asfloat(m.blob[2].x);
    c.metresPerUV = asfloat(m.blob[2].y);
    return c;
}

/** x across the u + v wires, y across the u - v wires, in UV units. */
public float2 ChainLinkCoords(float2 uv)
{
    return float2(uv.x + uv.y, uv.x - uv.y) * INV_SQRT2;
}

public float2 ChainLinkFootprint(float2 footprint)
{
    return float2(footprint.x + footprint.y) * INV_SQRT2;
}

/** Exact for a zero footprint (shadows, RT). */
public bool ChainLinkOpacityPasses(ChainLinkParams c, float2 uv, float2 footprint, float noise)
{
    float2 s = ChainLinkCoords(uv);
    float2 f = all(footprint <= 0.0) ? float2(0.0) : ChainLinkFootprint(footprint);
    float coverA = PulseCoverage(s.x, f.x, INV_SQRT2, c.wireRadius);
    float coverB = PulseCoverage(s.y, f.y, INV_SQRT2, c.wireRadius);
    float dither = PulseDither(max(f.x, f.y), INV_SQRT2, c.wireRadius);
    return CoverageTest(1.0 - (1.0 - coverA) * (1.0 - coverB), noise, dither);
}

public struct ChainLinkSurface
{
    public float3 normalTS;
    public float crook;
    public float random;
}

/**
 * Coiled wire: u + v runs in front bow toward the viewer, u - v runs behind bow away.
 * @param c
 * @param uv
 * @param footprint UV extent across each wire family
 * @param bBack seen from behind: the bow reverses and the u + v runs are the far layer
 * @param filter
 */
public ChainLinkSurface ShadeChainLink(ChainLinkParams c, float2 uv, float2 footprint, bool bBack, out float filter)
{
    float2 s = ChainLinkCoords(uv) / INV_SQRT2;
    float2 cell = round(s);
    float2 offset = (s - cell) * INV_SQRT2;
    bool bA = abs(offset.x) <= abs(offset.y);
    float radius = max(c.wireRadius, 1e-6);
    float h = INV_SQRT2;

    float x = clamp((bA ? offset.x : offset.y) / radius, -1.0, 1.0);
    float bulge = sqrt(saturate(1.0 - x * x));
    float3 acrossTS = bA ? float3(h, h, 0.0) : float3(h, -h, 0.0);
    float3 alongTS = bA ? float3(h, -h, 0.0) : float3(h, h, 0.0);

    float t = 2.0 * (frac(bA ? s.y : s.x) - 0.5);
    float arch = (bA != bBack ? 1.0 : -1.0) * c.weave * t * t * t;
    float3 wireN = normalize(acrossTS * x + float3(0.0, 0.0, bulge) + alongTS * (arch * bulge));

    float2 cornerUV = float2(offset.x + offset.y, offset.x - offset.y) * h;
    float hook = 2.5 * radius;
    float q = saturate(length(cornerUV) / hook);
    float3 domeN = float3(cornerUV / max(length(cornerUV), 1e-6) * q, sqrt(saturate(1.0 - q * q)));
    float knuckle = smoothstep(1.0, 0.4, q);

    filter = saturate((bA ? footprint.x : footprint.y) / radius - 1.0);
    ChainLinkSurface surface;
    surface.normalTS = normalize(lerp(normalize(lerp(wireN, domeN, knuckle)), float3(0.0, 0.0, 1.0), filter));
    surface.crook = bA != bBack ? 0.0 : saturate(1.0 - abs(bA ? offset.y : offset.x) / (3.0 * radius)) * (1.0 - knuckle) * (1.0 - filter);

    uint hash = uint(int(bA ? cell.x : cell.y)) * 0x9E3779B9u + (bA ? 0u : 0x68E31DA4u);
    hash ^= hash >> 16;
    hash *= 0x85EBCA6Bu;
    hash ^= hash >> 13;
    surface.random = lerp(float(hash & 0xFFFFu) / 65535.0, 0.5, filter);
    return surface;
}
