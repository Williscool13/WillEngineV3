import common_interop;
import constants_interop;
import model_interop;
import push_constant_interop;
import bindless_declarations;

struct VertexOutput {
    float4 position : SV_Position;
    float4 color : COLOR0;
};

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(32, 1, 1)]
void MeshDebugSolid(
    out indices uint3 triangles[32], out vertices VertexOutput vertices[96],
    uint3 gid: SV_GroupID,
    uint3 gtid: SV_GroupThreadID,
    uniform DebugSolidPushConstant pc)
{
    uint validThreads = min(pc.triangleCount - gid.x * 32, 32);
    SetMeshOutputCounts(validThreads * 3, validThreads);
    if (gtid.x >= validThreads) {
        return;
    }

    DebugSolidTriangle tri = pc.triangleBuffer[gid.x * 32 + gtid.x];
    SceneData scene = pc.sceneData[pc.sceneDataIndex];
    float4x4 viewProj = mul(scene.proj, scene.view);

    uint vBase = gtid.x * 3;
    triangles[gtid.x] = uint3(vBase, vBase + 1, vBase + 2);
    vertices[vBase + 0].position = mul(viewProj, float4(tri.a, 1.0));
    vertices[vBase + 1].position = mul(viewProj, float4(tri.b, 1.0));
    vertices[vBase + 2].position = mul(viewProj, float4(tri.c, 1.0));
    vertices[vBase + 0].color = tri.color;
    vertices[vBase + 1].color = tri.color;
    vertices[vBase + 2].color = tri.color;
}

[shader("fragment")]
float4 FragmentDebugSolid(VertexOutput input) : SV_Target0
{
    return input.color;
}
