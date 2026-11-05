//
// Created by William on 2025-12-25.
//

#ifndef WILL_ENGINE_OBJECT_LAYER_PAIR_FILTER_H
#define WILL_ENGINE_OBJECT_LAYER_PAIR_FILTER_H

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>

#include "layer_interface.h"

namespace Physics
{
class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
{
public:
    explicit ObjectLayerPairFilterImpl(const LayerTable& table) : table(&table) {}
    ~ObjectLayerPairFilterImpl() override = default;

    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::ObjectLayer inLayer2) const override { return table->Collides(inLayer1, inLayer2); }

private:
    const LayerTable* table;
};
} // Physics

#endif //WILL_ENGINE_OBJECT_LAYER_PAIR_FILTER_H
