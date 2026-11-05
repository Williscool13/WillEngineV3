//
// Created by William on 2026-11-05.
//

#include "layer_interface.h"

namespace Physics
{
LayerTable::LayerTable()
{
    const LayerDesc defaults[] = {{.bStatic = true}};
    Set(defaults);
}

void LayerTable::Set(Core::Span<const LayerDesc> descs)
{
    for (uint16_t i = 0; i < Layers::MAX_LAYERS; ++i) {
        layers[i] = i < descs.Size() ? descs[i] : LayerDesc{};
    }
    for (uint16_t a = 0; a < Layers::MAX_LAYERS; ++a) {
        pairs[a] = 0;
        broadPhases[a] = 0;
        for (uint16_t b = 0; b < Layers::MAX_LAYERS; ++b) {
            const bool bBoth = (layers[a].collidesWith & Layers::Bit(b)) != 0 && (layers[b].collidesWith & Layers::Bit(a)) != 0;
            if (!bBoth || (layers[a].bStatic && layers[b].bStatic)) { continue; }
            pairs[a] |= Layers::Bit(b);
            broadPhases[a] |= 1u << static_cast<JPH::BroadPhaseLayer::Type>(GetBroadPhase(b));
        }
    }
}

bool LayerTable::CollidesWith(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const
{
    return layer < Layers::MAX_LAYERS && (broadPhases[layer] & (1u << static_cast<JPH::BroadPhaseLayer::Type>(broadPhase))) != 0;
}

JPH::BroadPhaseLayer LayerTable::GetBroadPhase(JPH::ObjectLayer layer) const
{
    JPH_ASSERT(layer < Layers::MAX_LAYERS);
    return layer < Layers::MAX_LAYERS && layers[layer].bStatic ? BroadPhaseLayers::NON_MOVING : BroadPhaseLayers::MOVING;
}
} // Physics
