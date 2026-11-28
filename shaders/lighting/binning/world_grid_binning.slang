import push_constant_interop;
import common_interop;
import lights_interop;
import world_grid_interop;
import binning_common;
import reflection_probe_common;
import reflection_probe_interop;
import ddgi_interop;
import pbr_functions;

// Box: 15-axis OBB/AABB SAT (RTCD 4.4.1); worldToLocal row i = axis_i / extent_i.
static bool ReflectionProbeIntersectsCellAABB(ReflectionProbeGPU probe, float3 aabbMin, float3 aabbMax)
{
    float3 extent = ReflectionProbeWorldExtent(probe);
    float3 axis0 = normalize(probe.worldToLocal[0].xyz);
    float3 axis1 = normalize(probe.worldToLocal[1].xyz);
    float3 axis2 = normalize(probe.worldToLocal[2].xyz);
    float3 t = mul(probe.worldToLocal, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    float3 obbCenter = -(axis0 * extent.x * t.x + axis1 * extent.y * t.y + axis2 * extent.z * t.z);

    if ((probe.flags & REFLECTION_PROBE_FLAG_SPHERE) != 0u)
    {
        float radius = extent.x;
        return SqDistPointAABB(obbCenter, aabbMin, aabbMax) <= radius * radius;
    }

    float3 aabbCenter = (aabbMin + aabbMax) * 0.5;
    float3 ae = (aabbMax - aabbMin) * 0.5;
    float3 be = extent;
    float3 d = obbCenter - aabbCenter;

    float3 bu[3] = { axis0, axis1, axis2 };
    float R[3][3];
    float AbsR[3][3];
    [unroll]
    for (uint i = 0u; i < 3u; i++)
    {
        [unroll]
        for (uint j = 0u; j < 3u; j++)
        {
            R[i][j] = bu[j][i];
            AbsR[i][j] = abs(R[i][j]) + 1e-6;
        }
    }

    [unroll]
    for (uint i = 0u; i < 3u; i++)
    {
        float ra = ae[i];
        float rb = be[0] * AbsR[i][0] + be[1] * AbsR[i][1] + be[2] * AbsR[i][2];
        if (abs(d[i]) > ra + rb) { return false; }
    }

    [unroll]
    for (uint j = 0u; j < 3u; j++)
    {
        float ra = ae[0] * AbsR[0][j] + ae[1] * AbsR[1][j] + ae[2] * AbsR[2][j];
        float rb = be[j];
        if (abs(dot(d, bu[j])) > ra + rb) { return false; }
    }

    if (abs(d[2] * R[1][0] - d[1] * R[2][0]) > ae[1] * AbsR[2][0] + ae[2] * AbsR[1][0] + be[1] * AbsR[0][2] + be[2] * AbsR[0][1]) { return false; }
    if (abs(d[2] * R[1][1] - d[1] * R[2][1]) > ae[1] * AbsR[2][1] + ae[2] * AbsR[1][1] + be[0] * AbsR[0][2] + be[2] * AbsR[0][0]) { return false; }
    if (abs(d[2] * R[1][2] - d[1] * R[2][2]) > ae[1] * AbsR[2][2] + ae[2] * AbsR[1][2] + be[0] * AbsR[0][1] + be[1] * AbsR[0][0]) { return false; }
    if (abs(d[0] * R[2][0] - d[2] * R[0][0]) > ae[0] * AbsR[2][0] + ae[2] * AbsR[0][0] + be[1] * AbsR[1][2] + be[2] * AbsR[1][1]) { return false; }
    if (abs(d[0] * R[2][1] - d[2] * R[0][1]) > ae[0] * AbsR[2][1] + ae[2] * AbsR[0][1] + be[0] * AbsR[1][2] + be[2] * AbsR[1][0]) { return false; }
    if (abs(d[0] * R[2][2] - d[2] * R[0][2]) > ae[0] * AbsR[2][2] + ae[2] * AbsR[0][2] + be[0] * AbsR[1][1] + be[1] * AbsR[1][0]) { return false; }
    if (abs(d[1] * R[0][0] - d[0] * R[1][0]) > ae[0] * AbsR[1][0] + ae[1] * AbsR[0][0] + be[1] * AbsR[2][2] + be[2] * AbsR[2][1]) { return false; }
    if (abs(d[1] * R[0][1] - d[0] * R[1][1]) > ae[0] * AbsR[1][1] + ae[1] * AbsR[0][1] + be[0] * AbsR[2][2] + be[2] * AbsR[2][0]) { return false; }
    if (abs(d[1] * R[0][2] - d[0] * R[1][2]) > ae[0] * AbsR[1][2] + ae[1] * AbsR[0][2] + be[0] * AbsR[2][1] + be[1] * AbsR[2][0]) { return false; }

    return true;
}

static float WorldGridLightMass(LightInfo light, float3 aabbMin, float3 aabbMax)
{
    float d2 = max(SqDistPointAABB(light.position.xyz, aabbMin, aabbMax), LIGHT_GEOM_MIN_DIST2);
    return WorldGridLightPower(light) * LightFalloffScale(sqrt(d2), light.falloffBias) / d2;
}

static float WorldGridMeshletMass(EmissiveMeshlet meshlet, float3 aabbMin, float3 aabbMax)
{
    float3 gap = max(max(meshlet.aabbMin + meshlet.rangePad - aabbMax, aabbMin - (meshlet.aabbMax - meshlet.rangePad)), 0.0);
    return meshlet.power / max(dot(gap, gap), LIGHT_GEOM_MIN_DIST2);
}

// Analytic (area/sphere) only, matching FrustumBinning; triangle lights excluded.
static bool WorldGridLightReachesCell(LightInfo light, float3 aabbMin, float3 aabbMax, float3 center, float cellSize)
{
    float radius = light.range;
    float d2 = SqDistPointAABB(light.position.xyz, aabbMin, aabbMax);
    if (d2 > radius * radius) { return false; }
    if (light.type == LIGHT_TYPE_SPHERE) { return true; }
    return LightConeReaches(light.position.xyz, light.normal.xyz, light.right.xyz, light.up.xyz, light.right.w, light.up.w, light.type == LIGHT_TYPE_DISK, light.position.w, center, cellSize * 0.8661);
}

static void WorldGridCellBounds(uint level, uint3 cell, float3 camPos, out float3 center, out float cellSize, out float3 aabbMin, out float3 aabbMax)
{
    cellSize = WorldGridCellSizeAtLevel(level);
    center = WorldGridCellCenter(level, cell, camPos);
    aabbMin = center - cellSize * 0.5;
    aabbMax = center + cellSize * 0.5;
}

static const uint WORLD_GRID_SCATTER_THREADS = 64u;

[shader("compute")]
[numthreads(WORLD_GRID_SCATTER_THREADS, 1, 1)]
void ComputeWorldGridLightScatter(uniform WorldGridLightScatterPushConstant pc, uint3 groupID : SV_GroupID, uint3 threadID : SV_GroupThreadID)
{
    uint lightIndex = groupID.x;
    if (int(lightIndex) >= pc.lightData->analyticLightCount) { return; }
    LightInfo light = pc.lightData->lights[lightIndex];
    if (!(light.range > 0.0)) { return; }

    float3 camPos = pc.sceneData[pc.sceneDataIndex].cameraWorldPos.xyz;
    // Widened so cells exactly at the range edge are still tested
    float boxRadius = light.range * 1.0001 + 1e-3;
    for (uint level = 0u; level < WORLD_GRID_CASCADES; level++)
    {
        float cellSize = WorldGridCellSizeAtLevel(level);
        float3 origin = WorldGridCascadeOrigin(camPos, level);
        int3 lo = int3(floor((light.position.xyz - boxRadius - origin) / cellSize));
        int3 hi = int3(floor((light.position.xyz + boxRadius - origin) / cellSize));
        if (any(hi < int3(0)) || any(lo >= int3(WORLD_GRID_RES))) { continue; }
        lo = max(lo, int3(0));
        hi = min(hi, int3(WORLD_GRID_RES - 1u));
        if (any(hi < lo)) { continue; }
        uint3 dims = uint3(hi - lo) + 1u;
        uint cellCount = dims.x * dims.y * dims.z;

        for (uint i = threadID.x; i < cellCount; i += WORLD_GRID_SCATTER_THREADS)
        {
            uint3 cell = uint3(lo) + uint3(i % dims.x, (i / dims.x) % dims.y, i / (dims.x * dims.y));
            float3 center;
            float size;
            float3 aabbMin;
            float3 aabbMax;
            WorldGridCellBounds(level, cell, camPos, center, size, aabbMin, aabbMax);
            if (!WorldGridLightReachesCell(light, aabbMin, aabbMax, center, size)) { continue; }

            uint flatIndex = WorldGridFlatIndex(level, cell);
            uint slot;
            InterlockedAdd(pc.worldGridLightArrivals[flatIndex], 1u, slot);
            if (slot < MAX_LIGHTS_PER_WORLD_GRID_CELL) { pc.worldGridIndexList[flatIndex * MAX_LIGHTS_PER_WORLD_GRID_CELL + slot] = lightIndex; }
        }
    }
}

static float LightMassInSlot(WorldGridBinningPushConstant pc, uint slot, float3 aabbMin, float3 aabbMax)
{
    return WorldGridLightMass(pc.lightData->lights[pc.worldGridIndexList[slot]], aabbMin, aabbMax);
}

// Min-heap by mass: the weakest held light sits at offset
static void LightHeapSiftDown(WorldGridBinningPushConstant pc, uint offset, uint count, uint pos, float3 aabbMin, float3 aabbMax)
{
    uint held = pc.worldGridIndexList[offset + pos];
    float heldMass = WorldGridLightMass(pc.lightData->lights[held], aabbMin, aabbMax);
    while (true)
    {
        uint child = 2u * pos + 1u;
        if (child >= count) { break; }
        float childMass = LightMassInSlot(pc, offset + child, aabbMin, aabbMax);
        if (child + 1u < count)
        {
            float rightMass = LightMassInSlot(pc, offset + child + 1u, aabbMin, aabbMax);
            if (rightMass < childMass) { child++; childMass = rightMass; }
        }
        if (childMass >= heldMass) { break; }
        pc.worldGridIndexList[offset + pos] = pc.worldGridIndexList[offset + child];
        pos = child;
    }
    pc.worldGridIndexList[offset + pos] = held;
}

static float MeshletMassInSlot(WorldGridBinningPushConstant pc, uint slot, float3 aabbMin, float3 aabbMax)
{
    return WorldGridMeshletMass(pc.lightData->emissiveMeshlets[pc.worldGridEmissiveIndexList[slot]], aabbMin, aabbMax);
}

static void MeshletHeapSiftDown(WorldGridBinningPushConstant pc, uint offset, uint count, uint pos, float3 aabbMin, float3 aabbMax)
{
    uint held = pc.worldGridEmissiveIndexList[offset + pos];
    float heldMass = WorldGridMeshletMass(pc.lightData->emissiveMeshlets[held], aabbMin, aabbMax);
    while (true)
    {
        uint child = 2u * pos + 1u;
        if (child >= count) { break; }
        float childMass = MeshletMassInSlot(pc, offset + child, aabbMin, aabbMax);
        if (child + 1u < count)
        {
            float rightMass = MeshletMassInSlot(pc, offset + child + 1u, aabbMin, aabbMax);
            if (rightMass < childMass) { child++; childMass = rightMass; }
        }
        if (childMass >= heldMass) { break; }
        pc.worldGridEmissiveIndexList[offset + pos] = pc.worldGridEmissiveIndexList[offset + child];
        pos = child;
    }
    pc.worldGridEmissiveIndexList[offset + pos] = held;
}

// An overflowing cell keeps the strongest K rather than the first K to arrive
static void GatherStrongestLights(WorldGridBinningPushConstant pc, uint offset, float3 aabbMin, float3 aabbMax, float3 center, float cellSize)
{
    uint count = 0u;
    float weakestMass = 0.0;
    int analyticCount = pc.lightData->analyticLightCount;
    for (int i = 0; i < analyticCount; i++)
    {
        LightInfo light = pc.lightData->lights[i];
        if (!WorldGridLightReachesCell(light, aabbMin, aabbMax, center, cellSize)) { continue; }
        if (count < MAX_LIGHTS_PER_WORLD_GRID_CELL)
        {
            pc.worldGridIndexList[offset + count] = uint(i);
            count++;
            if (count == MAX_LIGHTS_PER_WORLD_GRID_CELL)
            {
                for (int p = int(MAX_LIGHTS_PER_WORLD_GRID_CELL / 2u) - 1; p >= 0; p--) { LightHeapSiftDown(pc, offset, count, uint(p), aabbMin, aabbMax); }
                weakestMass = LightMassInSlot(pc, offset, aabbMin, aabbMax);
            }
            continue;
        }
        if (WorldGridLightMass(light, aabbMin, aabbMax) <= weakestMass) { continue; }
        pc.worldGridIndexList[offset] = uint(i);
        LightHeapSiftDown(pc, offset, count, 0u, aabbMin, aabbMax);
        weakestMass = LightMassInSlot(pc, offset, aabbMin, aabbMax);
    }
}

// Same list every frame whatever order the scatter's atomics landed in
static void SortCellLights(WorldGridBinningPushConstant pc, uint offset, uint count)
{
    for (uint i = 1u; i < count; i++)
    {
        uint value = pc.worldGridIndexList[offset + i];
        uint j = i;
        while (j > 0u)
        {
            uint previous = pc.worldGridIndexList[offset + j - 1u];
            if (previous <= value) { break; }
            pc.worldGridIndexList[offset + j] = previous;
            j--;
        }
        pc.worldGridIndexList[offset + j] = value;
    }
}

// One thread per cell; membership must match WorldGridResolveCell exactly (lighting_pbr.slang reads it back).
[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeWorldGridBinning(uniform WorldGridBinningPushConstant pc, uint3 threadID : SV_DispatchThreadID)
{
    uint flatIndex = threadID.x;
    if (flatIndex >= WORLD_GRID_CELL_COUNT) { return; }

    uint level = flatIndex / WORLD_GRID_CELLS_PER_CASCADE;
    uint local = flatIndex % WORLD_GRID_CELLS_PER_CASCADE;
    uint3 cell = uint3(local % WORLD_GRID_RES, (local / WORLD_GRID_RES) % WORLD_GRID_RES, local / (WORLD_GRID_RES * WORLD_GRID_RES));

    SceneData scene = pc.sceneData[pc.sceneDataIndex];
    float3 camPos = scene.cameraWorldPos.xyz;

    float3 center;
    float cellSize;
    float3 aabbMin;
    float3 aabbMax;
    WorldGridCellBounds(level, cell, camPos, center, cellSize, aabbMin, aabbMax);

    uint indexOffset = flatIndex * MAX_LIGHTS_PER_WORLD_GRID_CELL;
    uint arrivals = pc.worldGridLightArrivals[flatIndex];
    uint count = min(arrivals, MAX_LIGHTS_PER_WORLD_GRID_CELL);
    if (arrivals > MAX_LIGHTS_PER_WORLD_GRID_CELL) { GatherStrongestLights(pc, indexOffset, aabbMin, aabbMax, center, cellSize); }
    SortCellLights(pc, indexOffset, count);
    pc.worldGridBuffer[flatIndex] = uint2(indexOffset, count);

    float analyticPowerSum = 0.0;
    for (uint k = 0u; k < count; k++)
    {
        analyticPowerSum += WorldGridLightPower(pc.lightData->lights[pc.worldGridIndexList[indexOffset + k]]);
    }

    uint meshletOffset = flatIndex * MAX_EMISSIVE_MESHLETS_PER_WORLD_GRID_CELL;
    uint meshletCount = 0u;
    float weakestMeshletMass = 0.0;
    int emissiveMeshCount = pc.bBinEmissive != 0u ? pc.lightData->emissiveMeshCount : 0;

    for (int p = 0; p < emissiveMeshCount; p++)
    {
        EmissiveMesh mesh = pc.lightData->emissiveMeshes[p];
        if (any(mesh.aabbMin > aabbMax) || any(mesh.aabbMax < aabbMin)) { continue; }

        for (uint g = mesh.firstMeshlet; g < mesh.firstMeshlet + mesh.meshletCount; g++)
        {
            EmissiveMeshlet meshlet = pc.lightData->emissiveMeshlets[g];
            if (any(meshlet.aabbMin > aabbMax) || any(meshlet.aabbMax < aabbMin)) { continue; }

            if (meshletCount < MAX_EMISSIVE_MESHLETS_PER_WORLD_GRID_CELL)
            {
                pc.worldGridEmissiveIndexList[meshletOffset + meshletCount] = g;
                meshletCount++;
                if (meshletCount == MAX_EMISSIVE_MESHLETS_PER_WORLD_GRID_CELL)
                {
                    for (int h = int(MAX_EMISSIVE_MESHLETS_PER_WORLD_GRID_CELL / 2u) - 1; h >= 0; h--) { MeshletHeapSiftDown(pc, meshletOffset, meshletCount, uint(h), aabbMin, aabbMax); }
                    weakestMeshletMass = MeshletMassInSlot(pc, meshletOffset, aabbMin, aabbMax);
                }
                continue;
            }
            if (WorldGridMeshletMass(meshlet, aabbMin, aabbMax) <= weakestMeshletMass) { continue; }
            pc.worldGridEmissiveIndexList[meshletOffset] = g;
            MeshletHeapSiftDown(pc, meshletOffset, meshletCount, 0u, aabbMin, aabbMax);
            weakestMeshletMass = MeshletMassInSlot(pc, meshletOffset, aabbMin, aabbMax);
        }
    }
    pc.worldGridEmissiveGrid[flatIndex] = uint2(meshletOffset, meshletCount);

    float meshletPowerSum = 0.0;
    for (uint k = 0u; k < meshletCount; k++)
    {
        meshletPowerSum += pc.lightData->emissiveMeshlets[pc.worldGridEmissiveIndexList[meshletOffset + k]].power;
    }
    pc.worldGridCellPower[flatIndex] = float2(analyticPowerSum, meshletPowerSum);

    // Two smallest-volume probes, 16 bits each. Written unconditionally: aliased RDG buffers are not zeroed.
    uint bestProbe = WORLD_GRID_PROBE_SLOT_SENTINEL;
    uint secondProbe = WORLD_GRID_PROBE_SLOT_SENTINEL;
    float bestProbeVolume = 1e30;
    float secondProbeVolume = 1e30;
    for (uint p = 0u; p < pc.reflectionProbeCount; p++)
    {
        ReflectionProbeGPU probe = pc.reflectionProbes[p];
        if (!ReflectionProbeIntersectsCellAABB(probe, aabbMin, aabbMax)) { continue; }
        float volume = ReflectionProbeVolume(probe);
        if (volume < bestProbeVolume)
        {
            secondProbeVolume = bestProbeVolume;
            secondProbe = bestProbe;
            bestProbeVolume = volume;
            bestProbe = p;
        }
        else if (volume < secondProbeVolume)
        {
            secondProbeVolume = volume;
            secondProbe = p;
        }
    }
    pc.worldGridProbeGrid[flatIndex] = (secondProbe << 16u) | bestProbe;

    uint volumeOffset = flatIndex * MAX_DDGI_VOLUMES_PER_WORLD_GRID_CELL;
    uint volumeCount = 0u;
    for (uint v = 0u; v < pc.ddgiVolumeCount; v++)
    {
        DDGIVolumeParams volume = pc.ddgiVolumes[v];
        float3 pad = float3(volume.normalBias + volume.viewBias);
        float3 windowMin = volume.origin + float3(volume.baseCell) * volume.probeSpacing - pad;
        float3 windowMax = volume.origin + float3(volume.baseCell + int3(volume.probeCount) - 1) * volume.probeSpacing + pad;
        if (any(windowMin > aabbMax) || any(windowMax < aabbMin)) { continue; }

        if (volumeCount == MAX_DDGI_VOLUMES_PER_WORLD_GRID_CELL)
        {
            volumeCount = WORLD_GRID_DDGI_OVERFLOW;
            break;
        }
        pc.worldGridDDGIIndexList[volumeOffset + volumeCount] = pc.ddgiVolumeSlotBase + v;
        volumeCount++;
    }
    pc.worldGridDDGIGrid[flatIndex] = uint2(volumeOffset, volumeCount);
}
