//
// Created by William on 2025-12-25.
//

#ifndef WILL_ENGINE_LAYER_INTERFACE_H
#define WILL_ENGINE_LAYER_INTERFACE_H

#include <Jolt/Jolt.h>

#include "JoltPhysics/Jolt/Physics/Collision/ObjectLayer.h"
#include "JoltPhysics/Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h"
#include "core/containers/span.h"
#include "physics/physics_layers.h"

namespace Physics
{
static_assert(sizeof(JPH::ObjectLayer) == sizeof(uint16_t), "Layers are uint16_t object layers");

namespace BroadPhaseLayers
{
    static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
    static constexpr JPH::BroadPhaseLayer MOVING(1);
    static constexpr JPH::uint NUM_LAYERS = 2;
}

/**
 * The object layers' collision rules, read live by Jolt's layer filters. Until Set, NON_MOVING is static and every layer collides with every other.
 * A layer's broad phase is fixed once a body is added on it, so Set must keep each layer's `bStatic` while bodies exist.
 */
class LayerTable
{
public:
    LayerTable();

    /** Layers past the end of `descs` collide with everything. */
    void Set(Core::Span<const LayerDesc> descs);

    [[nodiscard]] bool Collides(JPH::ObjectLayer a, JPH::ObjectLayer b) const { return a < Layers::MAX_LAYERS && b < Layers::MAX_LAYERS && (pairs[a] & Layers::Bit(b)) != 0; }
    [[nodiscard]] bool CollidesWith(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const;
    [[nodiscard]] JPH::BroadPhaseLayer GetBroadPhase(JPH::ObjectLayer layer) const;

private:
    LayerDesc layers[Layers::MAX_LAYERS]{};
    uint32_t pairs[Layers::MAX_LAYERS]{};
    /** Per layer, a bit per broad phase holding a layer it collides with. */
    uint32_t broadPhases[Layers::MAX_LAYERS]{};
};
} // Physics

#endif //WILL_ENGINE_LAYER_INTERFACE_H
