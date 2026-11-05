//
// Created by William on 2026-11-05.
//

#ifndef WILL_ENGINE_BALLANCE_LAYERS_H
#define WILL_ENGINE_BALLANCE_LAYERS_H

#include <cstdint>

#include "physics/physics_layers.h"

/** Ballance's object layers; NON_MOVING, MOVING and SENSOR are the engine's. Names and collision rules live in config/physics.wconfig. Ids are stored in scenes and prefabs as layer overrides, so never renumber. */
namespace Ballance::Layers
{
using Physics::Layers::Bit;
using Physics::Layers::MOVING;
using Physics::Layers::NON_MOVING;
using Physics::Layers::SENSOR;

inline constexpr uint16_t PLAYER = 2;
inline constexpr uint16_t DEBRIS = 4;
inline constexpr uint16_t IGNORE_DEBRIS = 5;
inline constexpr uint16_t CART = 6;
inline constexpr uint16_t CART_WALL = 7;
inline constexpr uint16_t CAMERA_PASSTHROUGH = 8;
} // Ballance::Layers

#endif //WILL_ENGINE_BALLANCE_LAYERS_H
