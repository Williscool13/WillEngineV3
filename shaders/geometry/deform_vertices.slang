import common_interop;
import model_interop;
import push_constant_interop;
import shader_functions;

// =============== Shader Summary ============
// One thread per template vertex per job. Tube rest pose: unit radius along +Y, joint i at y = i, every vertex on a ring.
// The ring centre follows a Hermite curve between joints (tangents from the joint frames), the ring itself the nlerp of the joint frames.

float3 RotateByQuat(float4 q, float3 v)
{
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

uint PackSnorm16x2(float2 v)
{
    int2 i = int2(round(clamp(v, -1.0, 1.0) * 32767.0));
    return (uint(i.x) & 0xFFFFu) | (uint(i.y) << 16);
}

uint PackTangentOct(float2 v, uint signBit)
{
    int2 i = int2(round(clamp(v, -1.0, 1.0) * 16383.0));
    return (uint(i.x) & 0x7FFFu) | ((uint(i.y) & 0x7FFFu) << 15) | (signBit & (1u << 30));
}

DeformedVertex PackDeformedVertex(float3 position, float3 normal, float3 tangent, uint tangentOct)
{
    DeformedVertex result;
    result.positionX = position.x;
    result.positionY = position.y;
    result.positionZ = position.z;
    result.normal = PackSnorm16x2(OctEncode(normal));
    result.tangent = PackTangentOct(OctEncode(tangent), tangentOct);
    return result;
}

DeformedVertex Skin(DeformVerticesPushConstant pc, DeformJob job, uint vertex, float3 rest, VertexAttribute attribute)
{
    uint words = job.skinInfluences / 2;
    uint base = job.skinOffset + vertex * words;
    uint jointWords[2] = { pc.skinBuffer[base], words == 4 ? pc.skinBuffer[base + 1] : 0u };
    uint weightWords[2] = { pc.skinBuffer[base + words / 2], words == 4 ? pc.skinBuffer[base + 3] : 0u };

    float3 restNormal = DecodeNormal(attribute);
    float3 restTangent = DecodeTangent(attribute);
    float3 position = 0.0;
    float3 normal = 0.0;
    float3 tangent = 0.0;
    for (uint i = 0; i < job.skinInfluences; ++i) {
        uint shift = (i & 3u) * 8u;
        float weight = float((weightWords[i >> 2] >> shift) & 0xFFu) / 255.0;
        if (weight == 0.0) { break; }
        uint joint = min((jointWords[i >> 2] >> shift) & 0xFFu, job.jointCount - 1);
        DeformJoint pose = pc.poses[job.poseOffset + joint];
        position += weight * (RotateByQuat(pose.rotation, rest * pose.position.w) + pose.position.xyz);
        normal += weight * RotateByQuat(pose.rotation, restNormal);
        tangent += weight * RotateByQuat(pose.rotation, restTangent);
    }
    return PackDeformedVertex(position, normalize(normal), normalize(tangent), attribute.tangentOct);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeDeformVertices(uniform DeformVerticesPushConstant pc, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    DeformJob job = pc.jobs[groupId.y];
    uint vertex = groupId.x * 64 + groupThreadId.x;
    if (vertex >= job.vertexCount) { return; }

    uint source = job.templateVertexBase + vertex;
    float3 rest = DecodePosition(pc.vertexPosBuffer[source], job.templateBoundsMin.xyz, job.templateBoundsExtent.xyz);
    VertexAttribute attribute = pc.vertexAttrBuffer[source];

    if (job.deformer == DEFORMER_SKIN) {
        pc.outVertices[job.outputOffset + vertex] = Skin(pc, job, vertex, rest, attribute);
        return;
    }

    uint links = job.jointCount - 1;
    float y = clamp(rest.y, 0.0, float(links));
    uint segment = min(uint(y), links - 1);
    float t = y - float(segment);

    DeformJoint j0 = pc.poses[job.poseOffset + segment];
    DeformJoint j1 = pc.poses[job.poseOffset + segment + 1];
    float4 q0 = j0.rotation;
    float4 q1 = dot(q0, j1.rotation) < 0.0 ? -j1.rotation : j1.rotation;
    float4 q = normalize(lerp(q0, q1, t));

    float3 p0 = j0.position.xyz;
    float3 p1 = j1.position.xyz;
    float span = length(p1 - p0);
    float3 m0 = RotateByQuat(q0, float3(0.0, 1.0, 0.0)) * span;
    float3 m1 = RotateByQuat(q1, float3(0.0, 1.0, 0.0)) * span;
    float t2 = t * t;
    float t3 = t2 * t;
    float3 centre = (2.0 * t3 - 3.0 * t2 + 1.0) * p0 + (t3 - 2.0 * t2 + t) * m0 + (3.0 * t2 - 2.0 * t3) * p1 + (t3 - t2) * m1;

    float3 position = centre + RotateByQuat(q, float3(rest.x, 0.0, rest.z) * job.radius);
    pc.outVertices[job.outputOffset + vertex] = PackDeformedVertex(position, RotateByQuat(q, DecodeNormal(attribute)), RotateByQuat(q, DecodeTangent(attribute)), attribute.tangentOct);
}
