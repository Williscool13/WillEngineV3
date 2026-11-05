//
// Created by William on 2025-12-25.
//

#include "broad_phase_layer_interface.h"

namespace Physics
{
BPLayerInterfaceImpl::BPLayerInterfaceImpl()
{
    mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
    mObjectToBroadPhase[Layers::MOVING] = BroadPhaseLayers::MOVING;
    mObjectToBroadPhase[Layers::PLAYER] = BroadPhaseLayers::MOVING;
    mObjectToBroadPhase[Layers::SENSOR] = BroadPhaseLayers::MOVING;
    mObjectToBroadPhase[Layers::DEBRIS] = BroadPhaseLayers::MOVING;
    mObjectToBroadPhase[Layers::IGNORE_DEBRIS] = BroadPhaseLayers::MOVING;
    mObjectToBroadPhase[Layers::CART] = BroadPhaseLayers::MOVING;
    mObjectToBroadPhase[Layers::CART_WALL] = BroadPhaseLayers::NON_MOVING;
    mObjectToBroadPhase[Layers::CAMERA_PASS] = BroadPhaseLayers::MOVING;
}

JPH::uint BPLayerInterfaceImpl::GetNumBroadPhaseLayers() const
{
    return BroadPhaseLayers::NUM_LAYERS;
}

JPH::BroadPhaseLayer BPLayerInterfaceImpl::GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const
{
    JPH_ASSERT(inLayer < Layers::NUM_LAYERS);
    return mObjectToBroadPhase[inLayer];
}

} // Physics