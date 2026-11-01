//
// Created by William on 2026-06-13.
//

#ifndef WILL_ENGINE_PHYSICS_SHAPE_HELPERS_H
#define WILL_ENGINE_PHYSICS_SHAPE_HELPERS_H

#include <glm/glm.hpp>

#include "physics_body_desc.h"
#include "asset-load/resources/model/model_types.h"

namespace Engine { struct ModelBounds; }

namespace Engine::Component
{
struct SplineMeshComponent;

void FillSplineParams(Engine::SplineParams& out, const SplineMeshComponent& splm);

/**
 * Builds the default collider for a procedural mesh: a matching primitive (box/sphere/capsule) where one fits exactly,
 * otherwise a Collider reusing the procedural params (kind resolved later by the analyzer). Primitive dimensions are pre-scaled by `scale`.
 */
PhysicsShapeDesc MakeProceduralShape(const Engine::ProceduralParams& params, const Engine::ProceduralRepeat& repeat, const glm::vec3& scale);

/**
 * Populates a Collider shape from the entity's attached mesh, resolving the source and baked
 * transform in StaticMesh > Procedural > Spline > Text3D priority. Clears the source and bakes an identity transform
 * when no mesh component is attached.
 */
void FitMeshShapeToEntity(Engine::SystemRegistry& registry, entt::entity entity, PhysicsShapeDesc& shape, const glm::vec3& scale);

/**
 * Fits a primitive shape (Box/Sphere/Capsule, per shape.geometry) to the given model bounds, pre-scaled by `scale`, and
 * bakes the attached mesh's render offset/rotation. shape.geometry must hold the primitive before calling.
 */
void FitPrimitiveShapeToEntity(Engine::SystemRegistry& registry, entt::entity entity, PhysicsShapeDesc& shape, const glm::vec3& scale, const Engine::ModelBounds& bounds);
} // Engine::Component

#endif //WILL_ENGINE_PHYSICS_SHAPE_HELPERS_H
