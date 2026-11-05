//
// Created by William on 2026-11-05.
//

#ifndef WILL_ENGINE_PHYSICS_LAYER_CONFIG_H
#define WILL_ENGINE_PHYSICS_LAYER_CONFIG_H

#include "core/containers/inline_string.h"
#include "physics/physics_layers.h"

namespace Core
{
class TlsfAllocator;
}

namespace Physics
{
class PhysicsWorld;
}

namespace Engine
{
/** The project's object layers, from config/physics.wconfig. A layer without a name is unused; ids are what scenes store, so a layer keeps its slot. */
struct PhysicsLayerConfig
{
    Core::InlineString<32> names[Physics::Layers::MAX_LAYERS]{};
    Physics::LayerDesc layers[Physics::Layers::MAX_LAYERS]{};
};

/** NON_MOVING, MOVING and SENSOR: named and typed by the engine. */
bool IsEngineLayer(uint16_t layer);

/** The engine layers' defaults overlaid with the file's layers. */
PhysicsLayerConfig ReadPhysicsLayerConfig();
bool WritePhysicsLayerConfig(const PhysicsLayerConfig& config, Core::TlsfAllocator* alloc);

void ApplyPhysicsLayerConfig(Physics::PhysicsWorld& world, const PhysicsLayerConfig& config);
} // Engine

#endif //WILL_ENGINE_PHYSICS_LAYER_CONFIG_H
