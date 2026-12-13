//
// Created by William on 2025-12-25.
//

#ifndef WILL_ENGINE_PHYSICS_CONFIG_H
#define WILL_ENGINE_PHYSICS_CONFIG_H

#include <cstdint>

namespace Physics
{
enum class CollisionEventType : uint8_t
{
    Added,
    Persisted,
};

inline constexpr float PHYSICS_TIMESTEP = 1 / 60.0f;
inline constexpr uint32_t PHYSICS_COLLISION_STEPS = 1;
inline constexpr uint32_t MAX_PHYSICS_STEPS_PER_FRAME = 8;
inline constexpr uint32_t MAX_TIMESCALE_STEPS_PER_FRAME = 64;

inline constexpr size_t PHYSICS_TEMP_ALLOCATOR_RESERVE = 64ull * 1024 * 1024;

inline constexpr int32_t MAX_PHYSICS_JOBS = 2048;
inline constexpr uint64_t TASK_BUFFER = 64;
inline constexpr int32_t MAX_PHYSICS_TASKS = 2048 + TASK_BUFFER;

// todo: these numbers are likely too high
inline constexpr uint32_t MAX_PHYSICS_BODIES = 65536;
inline constexpr uint32_t PHYSICS_BODY_MUTEX_COUNT = 0;
inline constexpr uint32_t MAX_BODY_PAIRS = 65536;
inline constexpr uint32_t MAX_CONTACT_CONSTRAINTS = 32768;

inline constexpr uint32_t MAX_BODY_ACTIVATION_EVENTS = 256;
static constexpr uint32_t MAX_COLLISION_EVENTS = 8192;
inline constexpr uint32_t MAX_CONVEYORS = 256;
inline constexpr uint32_t MAX_PHYSICS_CONSTRAINTS = 65536;

enum class DebugShapeColor : uint8_t
{
    Instance,
    Sleep,
    MotionType,
    ShapeType,
    Island,
};

struct DebugDrawSettings
{
    DebugShapeColor shapeColor{DebugShapeColor::Instance};
    bool bShape{true};
    bool bBounds{false};
    bool bCenterOfMass{false};
    bool bWorldTransform{false};
    bool bVelocity{false};
    bool bMassAndInertia{false};
    bool bSupportFunction{false};
    bool bSupportingFace{false};
};
} // Physics

#endif //WILL_ENGINE_PHYSICS_CONFIG_H