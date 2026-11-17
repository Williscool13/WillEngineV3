//
// Created by William on 2026-04-06.
//

#ifndef WILL_ENGINE_ASSET_LOAD_UTILS_H
#define WILL_ENGINE_ASSET_LOAD_UTILS_H
#include "core/containers/span.h"
#include "assets/resources/model/static_model.h"

namespace Core { class MemoryManager; }
struct meshopt_Meshlet;

namespace Assets {
struct UnpackedStaticModel;

Assets::Vertex CompressVertex(const Assets::FullVertex& fullVertex, const Assets::MeshBounds& bounds);

void CompressVertices(enki::TaskScheduler* scheduler, const Assets::FullVertex* src, uint32_t count, const Assets::MeshBounds& bounds, Assets::Vertex* dst);

Mat3 JacobiEigen3x3(const Mat3& symMat);

Assets::MeshBounds CalculateMeshBounds(Core::Span<Assets::FullVertex> vertices);
Assets::ModelBounds ComputeBounds(Core::Span<Vec3> positions);

/**
 * Rewrites a primitive's index stream in meshlet order, so meshlet m is the contiguous triangle run after the earlier meshlets' triangles.
 * @param indices the stream the meshlets were built from; overwritten, same length
 */
void ReorderIndicesByMeshlets(Core::Span<uint32_t> indices, const meshopt_Meshlet* meshlets, size_t meshletCount, const uint32_t* meshletVertices, const uint8_t* meshletTriangles);

/**
 * Before meshlet offsets are rebased.
 * @param bLocal every LOD's list, LOD0 included, goes into raw.lodIndices and stays model-local.
 */
void ExpandLodIndices(Core::MemoryManager* memoryManager, UnpackedStaticModel& raw, Core::HeapArray<PrimitiveLodIndices>& out, bool bLocal);

/** Decodes a compressed vertex's unorm16 quantized position back to model space (bit-exact match of the historical inline expansions). */
inline Vec3 DequantizeVertexPosition(const Assets::Vertex& v, const Vec3& boundsMin, const Vec3& boundsExtents)
{
    return Vec3{
        static_cast<float>(v.pos0 & 0xFFFF) / 65535.0f * boundsExtents.x + boundsMin.x,
        static_cast<float>(v.pos0 >> 16 & 0xFFFF) / 65535.0f * boundsExtents.y + boundsMin.y,
        static_cast<float>(v.pos1 & 0xFFFF) / 65535.0f * boundsExtents.z + boundsMin.z
    };
}

} // Assets

#endif //WILL_ENGINE_ASSET_LOAD_UTILS_H
