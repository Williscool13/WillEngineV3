import common_interop;
import push_constant_interop;

// =============== Shader Summary ============
// One workgroup per region, its threads striding over the region's words. Replaces a many-region vkCmdCopyBuffer, which the async queue issues region by region.

static const uint COPY_REGIONS_GROUP = 64;

[shader("compute")]
[numthreads(COPY_REGIONS_GROUP, 1, 1)]
void ComputeCopyRegions(uniform CopyRegionsPushConstant pc, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    uint regionIndex = groupId.x + groupId.y * COPY_REGIONS_MAX_GROUPS_X;
    if (regionIndex >= pc.regionCount) { return; }
    CopyRegion region = pc.regions[regionIndex];
    for (uint word = groupThreadId.x; word < region.wordCount; word += COPY_REGIONS_GROUP) {
        pc.destination[region.destinationWord + word] = pc.source[region.sourceWord + word];
    }
}
