//
// Created by William on 2026-04-06.
//

#include "asset_load_utils.h"

#include <cassert>

#include "assets/asset_load_types.h"
#include "core/containers/heap_array.h"
#include "core/memory/memory_manager.h"
#include "utils/logging/log.h"
#include "meshoptimizer/src/meshoptimizer.h"
#include "render/render_utils.h"

namespace Assets
{
static bool SharesPreviousLod(const Primitive& primitive, uint32_t lod)
{
    return primitive.meshletOffset[lod] == primitive.meshletOffset[lod - 1] && primitive.meshletCount[lod] == primitive.meshletCount[lod - 1];
}

void ExpandLodIndices(Core::MemoryManager* memoryManager, UnpackedStaticModel& raw, Core::HeapArray<PrimitiveLodIndices>& out, bool bLocal)
{
    const size_t primitiveCount = raw.primitives.Size();
    if (primitiveCount == 0) { return; }
    out = Core::HeapArray<PrimitiveLodIndices>(&memoryManager->Assets(), Core::AllocTag::AssetModel, primitiveCount);
    const auto lod0End = [&raw, primitiveCount](size_t p) { return p + 1 < primitiveCount ? raw.primitives[p + 1].indexOffset : raw.indices.Size(); };

    size_t extraCount = 0;
    for (size_t p = 0; p < primitiveCount; ++p) {
        const Primitive& primitive = raw.primitives[p];
        if (bLocal) { extraCount += lod0End(p) - primitive.indexOffset; }
        for (uint32_t lod = 1; lod < LOD_COUNT; ++lod) {
            if (SharesPreviousLod(primitive, lod)) { continue; }
            for (int32_t m = 0; m < primitive.meshletCount[lod]; ++m) {
                extraCount += raw.meshlets[primitive.meshletOffset[lod] + m].meshletTriangleCount * 3;
            }
        }
    }
    if (extraCount > 0) { raw.lodIndices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, extraCount); }

    size_t cursor = 0;
    for (size_t p = 0; p < primitiveCount; ++p) {
        const Primitive& primitive = raw.primitives[p];
        PrimitiveLodIndices& lods = out[p];
        const size_t end = lod0End(p);
        lods.indexOffset[0] = primitive.indexOffset;
        lods.triangleCount[0] = static_cast<uint32_t>((end - primitive.indexOffset) / 3);
        if (bLocal) {
            lods.indexOffset[0] = static_cast<uint32_t>(raw.indices.Size() + cursor);
            for (size_t i = primitive.indexOffset; i < end; ++i) { raw.lodIndices[cursor++] = raw.indices[i]; }
        }
        for (uint32_t lod = 1; lod < LOD_COUNT; ++lod) {
            if (SharesPreviousLod(primitive, lod)) {
                lods.indexOffset[lod] = lods.indexOffset[lod - 1];
                lods.triangleCount[lod] = lods.triangleCount[lod - 1];
                continue;
            }
            const size_t start = cursor;
            for (int32_t m = 0; m < primitive.meshletCount[lod]; ++m) {
                const Meshlet& meshlet = raw.meshlets[primitive.meshletOffset[lod] + m];
                const uint8_t* triangles = &raw.meshletTriangles[meshlet.meshletTriangleOffset];
                for (uint32_t i = 0; i < meshlet.meshletTriangleCount * 3; ++i) {
                    raw.lodIndices[cursor++] = meshlet.vertexOffset + raw.meshletVertices[meshlet.meshletVertexOffset + triangles[i]];
                }
            }
            lods.indexOffset[lod] = static_cast<uint32_t>(raw.indices.Size() + start);
            lods.triangleCount[lod] = static_cast<uint32_t>((cursor - start) / 3);
        }
    }
    assert(cursor == extraCount);
}

Assets::Vertex CompressVertex(const Assets::FullVertex& fullVertex, const Assets::MeshBounds& bounds)
{
    Assets::Vertex outVertex{};
    uint32_t px = static_cast<uint32_t>(meshopt_quantizeUnorm((fullVertex.position.x - bounds.aabb.min.x) / bounds.aabbExtents.x, 16));
    uint32_t py = static_cast<uint32_t>(meshopt_quantizeUnorm((fullVertex.position.y - bounds.aabb.min.y) / bounds.aabbExtents.y, 16));
    uint32_t pz = static_cast<uint32_t>(meshopt_quantizeUnorm((fullVertex.position.z - bounds.aabb.min.z) / bounds.aabbExtents.z, 16));
    outVertex.pos0 = px | (py << 16);
    outVertex.pos1 = pz;

    Vec2 octN = OctEncode(glm::normalize(fullVertex.normal));
    uint32_t nx = static_cast<uint16_t>(static_cast<int16_t>(meshopt_quantizeSnorm(octN.x, 16)));
    uint32_t ny = static_cast<uint16_t>(static_cast<int16_t>(meshopt_quantizeSnorm(octN.y, 16)));
    outVertex.normalOct = nx | (ny << 16);

    Vec2 octT = OctEncode(Vec3(fullVertex.tangent));
    uint32_t tx = static_cast<uint32_t>(meshopt_quantizeSnorm(octT.x, 15)) & 0x7FFFu;
    uint32_t ty = static_cast<uint32_t>(meshopt_quantizeSnorm(octT.y, 15)) & 0x7FFFu;
    uint32_t ts = fullVertex.tangent.w > 0.f ? 1u : 0u;
    outVertex.tangentOct = tx | (ty << 15) | (ts << 30);

    uint32_t tu = meshopt_quantizeHalf(fullVertex.uv.x);
    uint32_t tv = meshopt_quantizeHalf(fullVertex.uv.y);
    outVertex.texcoord = tu | (tv << 16);

    uint32_t cr = static_cast<uint32_t>(glm::clamp(fullVertex.color.x, 0.f, 1.f) * 255.f);
    uint32_t cg = static_cast<uint32_t>(glm::clamp(fullVertex.color.y, 0.f, 1.f) * 255.f);
    uint32_t cb = static_cast<uint32_t>(glm::clamp(fullVertex.color.z, 0.f, 1.f) * 255.f);
    uint32_t ca = static_cast<uint32_t>(glm::clamp(fullVertex.color.w, 0.f, 1.f) * 255.f);
    outVertex.color = cr | (cg << 8) | (cb << 16) | (ca << 24);

    return outVertex;
}

struct CompressVerticesTask final : enki::ITaskSet
{
    const Assets::FullVertex* src{};
    const Assets::MeshBounds* bounds{};
    Assets::Vertex* dst{};

    void ExecuteRange(enki::TaskSetPartition range, uint32_t) override
    {
        for (uint32_t i = range.start; i < range.end; ++i) {
            dst[i] = CompressVertex(src[i], *bounds);
        }
    }
};

void CompressVertices(enki::TaskScheduler* scheduler, const Assets::FullVertex* src, uint32_t count, const Assets::MeshBounds& bounds, Assets::Vertex* dst)
{
    constexpr uint32_t PARALLEL_THRESHOLD = 8192;
    if (!scheduler || count < PARALLEL_THRESHOLD) {
        for (uint32_t i = 0; i < count; ++i) {
            dst[i] = CompressVertex(src[i], bounds);
        }
        return;
    }

    CompressVerticesTask task;
    task.m_SetSize = count;
    task.m_MinRange = 4096;
    task.src = src;
    task.bounds = &bounds;
    task.dst = dst;
    scheduler->AddTaskSetToPipe(&task);
    scheduler->WaitforTask(&task);
}

void ReorderIndicesByMeshlets(Core::Span<uint32_t> indices, const meshopt_Meshlet* meshlets, size_t meshletCount, const uint32_t* meshletVertices, const uint8_t* meshletTriangles)
{
    size_t write = 0;
    for (size_t m = 0; m < meshletCount; ++m) {
        const meshopt_Meshlet& meshlet = meshlets[m];
        const uint32_t* verts = meshletVertices + meshlet.vertex_offset;
        const uint8_t* tris = meshletTriangles + meshlet.triangle_offset;
        for (uint32_t t = 0; t < meshlet.triangle_count * 3; ++t) {
            indices[write++] = verts[tris[t]];
        }
    }
    assert(write == indices.Size());
}

Mat3 JacobiEigen3x3(const Mat3& symMat)
{
    float a[3][3];
    float v[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            a[r][c] = symMat[c][r];

    for (int iter = 0; iter < 32; ++iter) {
        int p = 0, q = 1;
        float maxAbs = abs(a[0][1]);
        if (abs(a[0][2]) > maxAbs) {
            maxAbs = abs(a[0][2]);
            p = 0;
            q = 2;
        }
        if (abs(a[1][2]) > maxAbs) {
            maxAbs = abs(a[1][2]);
            p = 1;
            q = 2;
        }
        if (maxAbs < 1e-12f) break;

        const float apq = a[p][q];
        float theta = 0.5f * (a[q][q] - a[p][p]) / apq;
        float t = 1.f / (abs(theta) + sqrt(theta * theta + 1.f));
        if (theta < 0.f) t = -t;
        const float c = 1.f / sqrt(t * t + 1.f);
        const float s = t * c;

        a[p][p] -= t * apq;
        a[q][q] += t * apq;
        a[p][q] = a[q][p] = 0.f;

        for (int r = 0; r < 3; ++r) {
            if (r == p || r == q) continue;
            const float arp = a[r][p], arq = a[r][q];
            a[r][p] = a[p][r] = c * arp - s * arq;
            a[r][q] = a[q][r] = s * arp + c * arq;
        }
        for (int r = 0; r < 3; ++r) {
            const float vrp = v[r][p], vrq = v[r][q];
            v[r][p] = c * vrp - s * vrq;
            v[r][q] = s * vrp + c * vrq;
        }
    }

    Mat3 result;
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row)
            result[col][row] = v[row][col];
    return result;
}

Assets::MeshBounds CalculateMeshBounds(Core::Span<Assets::FullVertex> vertices)
{
    Assets::MeshBounds result{};

    for (const auto& v : vertices) {
        result.aabb.min = glm::min(result.aabb.min, v.position);
        result.aabb.max = glm::max(result.aabb.max, v.position);
    }

    Vec3 center = result.aabb.Center();
    float radiusSq = 0.f;
    for (const auto& v : vertices) {
        const Vec3 d = v.position - center;
        radiusSq = glm::max(radiusSq, glm::dot(d, d));
    }

    result.sphere.center = center;
    result.sphere.radius = glm::sqrt(radiusSq);
    result.aabbExtents = result.aabb.max - result.aabb.min;

    return result;
}

Assets::ModelBounds ComputeBounds(Core::Span<Vec3> positions)
{
    if (positions.IsEmpty()) return {};

    Assets::ModelBounds out{};

    const float invN = 1.f / static_cast<float>(positions.Size());

    Vec3 mn(FLT_MAX), mx(-FLT_MAX), centroidAccum(0.f);
    for (const auto& p : positions) {
        mn = glm::min(mn, p);
        mx = glm::max(mx, p);
        centroidAccum += p;
    }
    out.aabb.min = mn;
    out.aabb.max = mx;
    out.centroid = centroidAccum * invN;

    const Vec3 he = out.aabb.HalfExtents();
    out.dominantAxis = (he.x >= he.y && he.x >= he.z) ? 0 : (he.y >= he.z ? 1 : 2);

    const Vec3 center = (mn + mx) * 0.5f;
    float maxDist2 = 0.f;
    for (const auto& p : positions) {
        const Vec3 d = p - center;
        maxDist2 = std::max(maxDist2, glm::dot(d, d));
    }
    out.sphere.center = center;
    out.sphere.radius = sqrt(maxDist2);

    Mat3 cov(0.f);
    for (const auto& p : positions) {
        const Vec3 d = p - center;
        cov[0][0] += d.x * d.x;
        cov[1][1] += d.y * d.y;
        cov[2][2] += d.z * d.z;
        const float xy = d.x * d.y, xz = d.x * d.z, yz = d.y * d.z;
        cov[1][0] += xy;
        cov[0][1] += xy;
        cov[2][0] += xz;
        cov[0][2] += xz;
        cov[2][1] += yz;
        cov[1][2] += yz;
    }
    cov *= invN;

    const Mat3 axes = JacobiEigen3x3(cov);

    Vec3 minProj(FLT_MAX), maxProj(-FLT_MAX);
    for (const auto& p : positions) {
        const Vec3 d = p - center;
        const Vec3 proj(
            glm::dot(d, Vec3(axes[0])),
            glm::dot(d, Vec3(axes[1])),
            glm::dot(d, Vec3(axes[2])));
        minProj = glm::min(minProj, proj);
        maxProj = glm::max(maxProj, proj);
    }
    out.obb.halfExtents = (maxProj - minProj) * 0.5f;
    out.obb.center = center + axes * ((minProj + maxProj) * 0.5f);
    out.obb.orientation = glm::quat_cast(axes);

    return out;
}
} // Assets
