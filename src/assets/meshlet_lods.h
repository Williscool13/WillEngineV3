//
// Created by William on 2026-11-12.
//

#ifndef WILL_ENGINE_MESHLET_LODS_H
#define WILL_ENGINE_MESHLET_LODS_H

#include "assets/resources/model/static_model.h"
#include "core/containers/array.h"
#include "core/containers/heap_array.h"
#include "core/containers/span.h"
#include "meshoptimizer/src/meshoptimizer.h"
#include "render/shaders/constants_interop.h"

namespace Assets
{
struct MeshletLod
{
    Core::HeapArray<uint32_t> indices;
    uint32_t indexCount{0};
    Core::HeapArray<meshopt_Meshlet> meshlets;
    Core::HeapArray<uint32_t> meshletVertices;
    Core::HeapArray<uint8_t> meshletTriangles;
    uint32_t meshletCount{0};
    uint32_t meshletVertexCount{0};
    uint32_t meshletTriangleCount{0};
};

using MeshletLods = Core::Array<MeshletLod, LOD_COUNT>;

/**
 * Builds levelCount LODs over one vertex buffer. level 0 from lod0Indices, each later level simplified from the one before.
 */
void BuildMeshletLods(Core::TlsfAllocator* scratch, Core::AllocTag tag, Core::Span<const FullVertex> vertices, Core::HeapArray<uint32_t>&& lod0Indices, uint32_t levelCount, MeshletLods& out);

void BuildMeshletsForLods(Core::TlsfAllocator* scratch, Core::AllocTag tag, Core::Span<const FullVertex> vertices, uint32_t levelCount, MeshletLods& out);
} // Assets

#endif //WILL_ENGINE_MESHLET_LODS_H
