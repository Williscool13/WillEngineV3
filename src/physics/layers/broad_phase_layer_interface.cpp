//
// Created by William on 2025-12-25.
//

#include "broad_phase_layer_interface.h"

namespace Physics
{
JPH::uint BPLayerInterfaceImpl::GetNumBroadPhaseLayers() const
{
    return BroadPhaseLayers::NUM_LAYERS;
}

JPH::BroadPhaseLayer BPLayerInterfaceImpl::GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const
{
    return table->GetBroadPhase(inLayer);
}
} // Physics