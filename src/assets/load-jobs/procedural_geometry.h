//
// Created by William on 2026-07-03.
//

#ifndef WILL_ENGINE_PROCEDURAL_GEOMETRY_H
#define WILL_ENGINE_PROCEDURAL_GEOMETRY_H

#include "core/containers/vector.h"
#include "core/memory/tlsf_allocator.h"
#include "assets/resources/model/model_types.h"

namespace Assets
{
/**
 * Raw geometry generators for the non-analytic ("exotic") procedural types, factored out of ProceduralModelLoadSlot so both the render model slot and the physics collider slot can build the same mesh. Vulkan-free; write into caller-provided vectors backed by @p scratch. Return false on empty output.
 */
bool GenerateKleinBottleGeometry(const Assets::KleinBottleParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
bool GenerateTrefoilKnotGeometry(const Assets::TrefoilKnotParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
bool GenerateCurvedRampGeometry(const Assets::CurvedRampParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
bool GenerateBowlGeometry(const Assets::BowlParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
/** Solid or hollow; only the hollow form is non-analytic, but the render slot builds both here. */
bool GenerateHemisphereGeometry(const Assets::HemisphereParams& p, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
bool GeneratePipeGeometry(const Assets::PipeParams& p, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
bool GeneratePolarCofferedSlabGeometry(const Assets::CofferedSlabParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);

/** Dispatches to the matching exotic generator; returns false for analytic/monostate types (those have primitive/analytic colliders and never reach here). */
bool GenerateNonAnalyticProceduralGeometry(const Assets::ProceduralParams& params, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices);
} // Assets

#endif //WILL_ENGINE_PROCEDURAL_GEOMETRY_H
