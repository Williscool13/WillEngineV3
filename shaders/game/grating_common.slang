module grating_common;

import model_interop;

public static const uint MATERIAL_OPACITY_GRATING = 1;

public static const float GRATING_MISS = 1e30;

// Ballance::GratingMaterial. Bars periodic in u, rods in v, both hanging below the quad.
public struct GratingParams
{
    public float4 color;
    public float metallic;
    public float roughness;
    public float barPitch;
    public float barWidth;
    public float barHeight;
    public float rodPitch;
    public float rodWidth;
    public float rodHeight;
    public float cavity;
    public float metresPerUV;
    public float edgeRadius;
    public float wear;
    public float variation;
}

public GratingParams LoadGrating(MaterialProperties m)
{
    GratingParams g;
    g.color = asfloat(m.blob[0]);
    g.metallic = asfloat(m.blob[1].x);
    g.roughness = asfloat(m.blob[1].y);
    g.barPitch = max(asfloat(m.blob[1].z), 1e-3);
    g.barWidth = asfloat(m.blob[1].w);
    g.barHeight = asfloat(m.blob[2].x);
    g.rodPitch = max(asfloat(m.blob[2].y), 1e-3);
    g.rodWidth = asfloat(m.blob[2].z);
    g.rodHeight = asfloat(m.blob[2].w);
    g.cavity = asfloat(m.blob[3].x);
    g.metresPerUV = asfloat(m.blob[3].y);
    g.edgeRadius = asfloat(m.blob[3].z);
    g.wear = asfloat(m.blob[3].w);
    g.variation = asfloat(m.blob[4].x);
    return g;
}

// glTF bitangents point down v
public float3 GratingDirection(float3 rayDir, float3 T, float3 B, float3 N)
{
    rayDir = normalize(rayDir);
    float3 d = float3(dot(rayDir, T), -dot(rayDir, B), dot(rayDir, N));
    d.z = abs(d.z) < 1e-4 ? (d.z < 0.0 ? -1e-4 : 1e-4) : d.z;
    return d;
}

/**
 * Slabs of width w centred on multiples of p, spanning z in [-h, 0], against a ray crossing z = 0 at c0 when t = 0.
 * @param face 0 for the horizontal face, otherwise the side face normal's sign along c
 */
float GratingFamily(float c0, float dc, float dz, float p, float w, float h, float tMin, out float face)
{
    face = 0.0;
    if (w <= 0.0 || h <= 0.0) {
        return GRATING_MISS;
    }
    float tBottom = -h / dz;
    float tEnter = max(min(0.0, tBottom), tMin);
    float tExit = max(0.0, tBottom);
    if (tEnter > tExit) {
        return GRATING_MISS;
    }
    float ce = c0 + dc * tEnter;
    float x = ce - p * round(ce / p);
    if (abs(x) <= 0.5 * w) {
        return tEnter;
    }
    if (abs(dc) < 1e-7) {
        return GRATING_MISS;
    }
    float s = dc < 0.0 ? -1.0 : 1.0;
    float dist = -0.5 * w - x * s;
    dist -= p * floor(dist / p);
    float t = tEnter + dist / abs(dc);
    face = -s;
    return t <= tExit ? t : GRATING_MISS;
}

public struct GratingHit
{
    public float tBar;
    public float tRod;
    public float t;
    public float3 normalTS;
    public float depth;

    public bool Hit() { return t < GRATING_MISS; }
}

/** @param tMin ray start in UV units from the quad crossing */
public GratingHit TraceGrating(GratingParams g, float2 uv, float3 dir, float tMin = -GRATING_MISS)
{
    float barFace;
    float rodFace;
    GratingHit h;
    h.tBar = GratingFamily(uv.x, dir.x, dir.z, g.barPitch, g.barWidth, g.barHeight, tMin, barFace);
    h.tRod = GratingFamily(uv.y, dir.y, dir.z, g.rodPitch, g.rodWidth, g.rodHeight, tMin, rodFace);
    bool bBar = h.tBar <= h.tRod;
    h.t = bBar ? h.tBar : h.tRod;
    float face = bBar ? barFace : rodFace;
    h.normalTS = face == 0.0 ? float3(0.0, 0.0, dir.z < 0.0 ? 1.0 : -1.0) : (bBar ? float3(face, 0.0, 0.0) : float3(0.0, face, 0.0));
    h.depth = h.Hit() ? saturate(-dir.z * h.t / max(g.barHeight, 1e-6)) : 1.0;
    return h;
}

public struct GratingSurface
{
    public float3 normalTS;
    public float top;
    public float random;
}

/**
 * Rounds the hit slab's long edges and identifies the slab, for shading only.
 * @param footprint UV extent of the pixel along u and v; the rounding fades once it is sub-pixel
 */
public GratingSurface ShadeGratingHit(GratingParams g, float2 uv, float3 dir, GratingHit h, float2 footprint)
{
    bool bBar = h.tBar <= h.tRod;
    float c = bBar ? uv.x + dir.x * h.t : uv.y + dir.y * h.t;
    float p = bBar ? g.barPitch : g.rodPitch;
    float w = bBar ? g.barWidth : g.rodWidth;
    float height = bBar ? g.barHeight : g.rodHeight;
    float index = round(c / p);
    float x = c - p * index;
    float z = dir.z * h.t;

    bool bSide = h.normalTS.z == 0.0;
    float sideSign = bSide ? (bBar ? h.normalTS.x : h.normalTS.y) : (x < 0.0 ? -1.0 : 1.0);
    float3 sideN = bBar ? float3(sideSign, 0.0, 0.0) : float3(0.0, sideSign, 0.0);
    bool bNearTop = -z < height + z;
    float3 capN = float3(0.0, 0.0, bSide ? (bNearTop ? 1.0 : -1.0) : h.normalTS.z);
    float edgeDistance = bSide ? min(-z, height + z) : 0.5 * w - abs(x);
    float radius = max(g.edgeRadius, 1e-6);
    float a = (0.25 * 3.14159265) * saturate(1.0 - edgeDistance / radius) * saturate(2.0 - (bBar ? footprint.x : footprint.y) / radius);

    GratingSurface s;
    float3 faceN = bSide ? sideN : capN;
    float3 edgeN = bSide ? capN : sideN;
    s.normalTS = cos(a) * faceN + sin(a) * edgeN;
    s.top = saturate(s.normalTS.z);

    uint hash = uint(int(index)) * 0x9E3779B9u + (bBar ? 0u : 0x68E31DA4u);
    hash ^= hash >> 16;
    hash *= 0x85EBCA6Bu;
    hash ^= hash >> 13;
    s.random = float(hash & 0xFFFFu) / 65535.0;
    return s;
}

float GratingFamilyCoverage(float dc, float dz, float p, float w, float h)
{
    if (w <= 0.0 || h <= 0.0) {
        return 0.0;
    }
    return saturate((w + h * abs(dc / dz)) / p);
}

/**
 * Exact while a family's pitch spans several pixels along its own axis, then that family fades to its projected coverage against noise for TAA to resolve.
 * @param footprint UV extent of the pixel along u and v, 0 for exact
 */
public bool GratingOpacityPasses(GratingParams g, float2 uv, float3 rayDir, float3 T, float3 B, float3 N, float2 footprint, float noise, float originDistance)
{
    float3 dir = GratingDirection(rayDir, T, B, N);
    float tMin = originDistance < GRATING_MISS ? -originDistance / max(g.metresPerUV, 1e-6) + 1e-3 * g.barWidth : -GRATING_MISS;
    GratingHit h = TraceGrating(g, uv, dir, tMin);
    if (all(footprint <= 0.0)) {
        return h.Hit();
    }
    float kBar = saturate(4.0 * footprint.x / g.barPitch - 1.0);
    float kRod = saturate(4.0 * footprint.y / g.rodPitch - 1.0);
    float cBar = lerp(h.tBar < GRATING_MISS ? 1.0 : 0.0, GratingFamilyCoverage(dir.x, dir.z, g.barPitch, g.barWidth, g.barHeight), kBar);
    float cRod = lerp(h.tRod < GRATING_MISS ? 1.0 : 0.0, GratingFamilyCoverage(dir.y, dir.z, g.rodPitch, g.rodWidth, g.rodHeight), kRod);
    return noise < 1.0 - (1.0 - cBar) * (1.0 - cRod);
}
