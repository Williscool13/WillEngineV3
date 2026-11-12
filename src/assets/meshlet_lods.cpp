//
// Created by William on 2026-11-12.
//

#include "meshlet_lods.h"

#include <cstring>

#include <tracy/Tracy.hpp>

#include "assets/asset_load_utils.h"

namespace Assets
{
static void CopyLevel(Core::TlsfAllocator* scratch, Core::AllocTag tag, const MeshletLod& from, MeshletLod& to)
{
    to.indices = Core::HeapArray<uint32_t>(scratch, tag, from.indices.Size());
    memcpy(to.indices.Data(), from.indices.Data(), from.indexCount * sizeof(uint32_t));
    to.indexCount = from.indexCount;
}

static void SimplifyLevel(Core::TlsfAllocator* scratch, Core::AllocTag tag, Core::Span<const FullVertex> vertices, const MeshletLod& from, MeshletLod& to, float threshold)
{
    ZoneScopedN("Generate LOD");
    const size_t targetIndexCount = static_cast<size_t>(static_cast<float>(from.indexCount) * threshold) / 3 * 3;
    if (targetIndexCount < 3) {
        CopyLevel(scratch, tag, from, to);
        return;
    }

    to.indices = Core::HeapArray<uint32_t>(scratch, tag, from.indices.Size());
    constexpr float NORMAL_WEIGHTS[3]{1.0f, 1.0f, 1.0f};
    const size_t simplifiedCount = meshopt_simplifyWithAttributes(
        to.indices.Data(), from.indices.Data(), from.indexCount,
        &vertices[0].position.x, vertices.Size(), sizeof(FullVertex),
        &vertices[0].normal.x, sizeof(FullVertex), NORMAL_WEIGHTS, 3,
        nullptr, targetIndexCount, 0.01f);
    if (simplifiedCount < 3) {
        CopyLevel(scratch, tag, from, to);
        return;
    }
    to.indexCount = static_cast<uint32_t>(simplifiedCount);
}

static void BuildLevelMeshlets(Core::TlsfAllocator* scratch, Core::AllocTag tag, Core::Span<const FullVertex> vertices, MeshletLod& level)
{
    ZoneScopedN("Build Meshlets LOD");
    const size_t maxMeshlets = meshopt_buildMeshletsBound(level.indexCount, MESHLET_MAX_VERTICES, MESHLET_MAX_TRIANGLES);
    level.meshlets = Core::HeapArray<meshopt_Meshlet>(scratch, tag, maxMeshlets);
    level.meshletVertices = Core::HeapArray<uint32_t>(scratch, tag, maxMeshlets * MESHLET_MAX_VERTICES);
    level.meshletTriangles = Core::HeapArray<uint8_t>(scratch, tag, maxMeshlets * MESHLET_MAX_TRIANGLES * 3);

    level.meshletCount = static_cast<uint32_t>(meshopt_buildMeshlets(
        level.meshlets.Data(), level.meshletVertices.Data(), level.meshletTriangles.Data(),
        level.indices.Data(), level.indexCount,
        &vertices[0].position.x, vertices.Size(), sizeof(FullVertex),
        MESHLET_MAX_VERTICES, MESHLET_MAX_TRIANGLES, 0.0f));

    for (uint32_t m = 0; m < level.meshletCount; ++m) {
        const meshopt_Meshlet& meshlet = level.meshlets[m];
        meshopt_optimizeMeshlet(&level.meshletVertices[meshlet.vertex_offset], &level.meshletTriangles[meshlet.triangle_offset], meshlet.triangle_count, meshlet.vertex_count);
    }

    const meshopt_Meshlet& last = level.meshlets[level.meshletCount - 1];
    level.meshletVertexCount = last.vertex_offset + last.vertex_count;
    level.meshletTriangleCount = last.triangle_offset + last.triangle_count * 3;
}

void BuildMeshletLods(Core::TlsfAllocator* scratch, Core::AllocTag tag, Core::Span<const FullVertex> vertices, Core::HeapArray<uint32_t>&& lod0Indices, uint32_t levelCount, MeshletLods& out)
{
    constexpr float THRESHOLDS[LOD_COUNT - 1]{0.5f, 0.5f, 0.3f};
    out[0].indexCount = static_cast<uint32_t>(lod0Indices.Size());
    out[0].indices = std::move(lod0Indices);
    for (uint32_t lod = 1; lod < levelCount; ++lod) {
        SimplifyLevel(scratch, tag, vertices, out[lod - 1], out[lod], THRESHOLDS[lod - 1]);
    }
    BuildMeshletsForLods(scratch, tag, vertices, levelCount, out);
}

void BuildMeshletsForLods(Core::TlsfAllocator* scratch, Core::AllocTag tag, Core::Span<const FullVertex> vertices, uint32_t levelCount, MeshletLods& out)
{
    for (uint32_t lod = 0; lod < levelCount; ++lod) {
        BuildLevelMeshlets(scratch, tag, vertices, out[lod]);
    }
    ReorderIndicesByMeshlets(Core::Span<uint32_t>(out[0].indices.Data(), out[0].indexCount), out[0].meshlets.Data(), out[0].meshletCount, out[0].meshletVertices.Data(), out[0].meshletTriangles.Data());
}
} // Assets
