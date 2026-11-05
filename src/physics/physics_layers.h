//
// Created by William on 2026-10-22.
//

#ifndef WILL_ENGINE_PHYSICS_LAYERS_H
#define WILL_ENGINE_PHYSICS_LAYERS_H

#include <cstdint>

namespace Physics::Layers
{
/** Bodies the engine creates static without a layer override. */
inline constexpr uint16_t NON_MOVING = 0;
/** Bodies the engine creates dynamic or kinematic without a layer override. */
inline constexpr uint16_t MOVING = 1;
/** Sensor bodies without a layer override. */
inline constexpr uint16_t SENSOR = 3;
/** Every other id below this is the game's to define through PhysicsWorld::SetLayers. */
inline constexpr uint16_t MAX_LAYERS = 32;

/** For layer masks: a query given Bit(SENSOR) | Bit(MOVING) skips both. */
constexpr uint32_t Bit(uint16_t layer) { return 1u << layer; }

inline constexpr uint32_t ALL = ~0u;
} // Physics::Layers

namespace Physics
{
/** One object layer. Two layers collide when each lists the other in `collidesWith` and not both are static. */
struct LayerDesc
{
    /** Static layers share Jolt's non-moving broad phase. */
    bool bStatic{false};
    uint32_t collidesWith{Layers::ALL};
};
} // Physics

#endif //WILL_ENGINE_PHYSICS_LAYERS_H
