import common_interop;
import model_interop;
import flags_interop;
import instance_mask_interop;
import push_constant_interop;
import model_common;

// =============== Shader Summary ============
// One VkAccelerationStructureInstanceKHR per instance slot. Dead slots get a null reference, which the build skips, so nothing compacts.

[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeTLASInstances(uniform TLASInstancePushConstant pc, uint3 dtid : SV_DispatchThreadID)
{
    uint slot = dtid.x;
    if (slot >= pc.instanceCount) { return; }

    Instance inst = pc.instanceBuffer[slot];

    AccelerationStructureInstance entry;
    entry.transformRow0 = float4(0.0);
    entry.transformRow1 = float4(0.0);
    entry.transformRow2 = float4(0.0);
    entry.instanceCustomIndexAndMask = 0;
    entry.sbtOffsetAndFlags = 0;
    entry.accelerationStructureReference = 0;

    uint64_t blas = inst.blasDeviceAddress;
    float4x4 m = float4x4(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0);
    uint64_t deformedBlas = pc.deformBlasAddresses[min(DeformRow(inst), max(pc.deformBlasCount, 1u) - 1u)];
    if (IsDeformed(inst)) {
        blas = inst.deformIndex < pc.deformBlasCount ? deformedBlas : 0;
    }
    else if (blas != 0) {
        m = LoadModel(pc.modelBuffer, inst, pc.sceneData->modelCopy).modelMatrix;
    }

    if (blas != 0) {
        entry.transformRow0 = m[0];
        entry.transformRow1 = m[1];
        entry.transformRow2 = m[2];

        bool bLightProxy = inst.lightIndex != 0xFFFFFFFFu;
        uint mask = bLightProxy ? INSTANCE_MASK_LIGHT_PROXY : (INSTANCE_MASK_OCCLUDER | INSTANCE_MASK_SUN_OCCLUDER);
        if (!bLightProxy && (inst.flags & INSTANCE_FLAG_DDGI_VISIBLE) != 0) { mask |= INSTANCE_MASK_DDGI; }

        MaterialProperties material = pc.materialBuffer[inst.materialIndex];
        uint alphaMode = uint(material.alphaProperties.y);
        // todo: transparency
        if (alphaMode == MATERIAL_ALPHA_BLEND) { mask = 0u; }
        bool bCutout = (inst.flags & INSTANCE_FLAG_ALPHA_CUTOUT) != 0 && alphaMode == MATERIAL_ALPHA_CUTOUT;
        uint flags = GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE | (bCutout ? GEOMETRY_INSTANCE_FORCE_NO_OPAQUE : 0u);

        entry.instanceCustomIndexAndMask = (slot & 0x00FFFFFFu) | ((mask & 0xFFu) << 24);
        entry.sbtOffsetAndFlags = (flags & 0xFFu) << 24;
        entry.accelerationStructureReference = blas;
    }

    pc.outInstances[slot] = entry;
}
