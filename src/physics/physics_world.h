//
// Created by William on 2025-12-25.
//

#ifndef WILL_ENGINE_PHYSICS_WORLD_H
#define WILL_ENGINE_PHYSICS_WORLD_H

#include <cstdint>

#include "body_handle.h"
#include "constraint_handle.h"
#include "physics_config.h"
#include "physics_layers.h"
#include "core/containers/span.h"
#include "core/containers/arena_fixed_vector.h"
#include "core/containers/arena_vector.h"
#include "core/types/aabb.h"
#include "core/types/debug_line.h"

namespace Core
{
struct TimeFrame;
class MemoryManager;
}

namespace enki
{
class TaskScheduler;
}

namespace Physics
{
class JoltWorld;

enum class MotionType : uint8_t { Static, Kinematic, Dynamic };

struct BodyCounts
{
    uint32_t total{0};
    uint32_t staticBodies{0};
    uint32_t kinematic{0};
    uint32_t kinematicAwake{0};
    uint32_t dynamic{0};
    uint32_t dynamicAwake{0};
};

struct CastHit
{
    /** Along the cast, 0 at its origin and 1 at its end. */
    float fraction{1.0f};
    BodyHandle body;
    /** World surface normal at the hit; CastRay only. */
    Vec3 normal{0.0f};
};

struct BodyState
{
    MotionType motionType{MotionType::Static};
    uint16_t objectLayer{0};
    bool bAwake{false};
    Vec3 linearVelocity{0.0f};
    Vec3 angularVelocity{0.0f};
};

/** Another body a body's shape is touching: contact count, distinct sub-shapes touched, and the deepest penetration. */
struct BodyTouch
{
    BodyHandle body;
    uint32_t contacts{0};
    uint32_t subShapes{0};
    float maxPenetration{-1e30f};
};

enum class ConstraintType : uint8_t { Fixed, Point, Hinge, Slider, Pulley, Distance };

/** World space; an invalid bodyB is the world. */
struct ConstraintDesc
{
    ConstraintType type{ConstraintType::Point};
    BodyHandle bodyA;
    BodyHandle bodyB;
    Vec3 point{0.0f};
    Vec3 axis{0.0f, 1.0f, 0.0f};
    Vec3 normal{1.0f, 0.0f, 0.0f};
    bool bLimits{false};
    float limitMin{0.0f};
    float limitMax{0.0f};
    float motorFrequency{0.0f};
    float motorDamping{1.0f};
    float motorTarget{0.0f};
    Vec3 pulleyBodyPointA{0.0f};
    Vec3 pulleyBodyPointB{0.0f};
    Vec3 pulleyFixedA{0.0f};
    Vec3 pulleyFixedB{0.0f};
    float pulleyRatio{1.0f};
    float pulleyMinLength{0.0f};
    /** -1 takes the length at creation. */
    float pulleyMaxLength{-1.0f};
    Vec3 distancePointB{0.0f};
    float distanceMin{0.0f};
    float distanceMax{-1.0f};
    bool bDebugDraw{true};
};

struct BodyPose
{
    Vec3 position{0.0f};
    Quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    Vec3 linearVelocity{0.0f};
    Vec3 angularVelocity{0.0f};
    bool bAwake{true};
};

struct RopeDesc
{
    Core::Span<const Vec3> points;
    Core::Span<const BodyPose> poses;
    uint64_t cutJoints{0};
    bool bPinA{true};
    bool bPinB{true};
    Vec3 anchorA{0.0f};
    Vec3 anchorB{0.0f};
    BodyHandle bodyA;
    BodyHandle bodyB;
    bool bClampA{false};
    bool bClampB{false};
    bool bLoop{false};
    uint32_t collisionGroup{0};
    float radius{0.05f};
    float mass{1.0f};
    float damping{0.1f};
    float maxBend{0.0f};
    uint16_t layer{Layers::MOVING};
    bool bAwake{true};
};

class PhysicsWorld
{
public:
    static constexpr const char* COMPONENT_NAME = "PhysicsWorld";

    explicit PhysicsWorld(Core::MemoryManager& memoryManager, enki::TaskScheduler* scheduler);
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    /** The Jolt side, for the engine's physics integration only (jolt_world.h). */
    JoltWorld& Jolt() { return *jolt; }
    const JoltWorld& Jolt() const { return *jolt; }

    void Step(float deltaTime);
    void ClearCollisionEvents();
    void ClearActivationEvents();

    Core::ArenaFixedVector<BodyHandle> QueryBodiesInBox(Core::Arena* arena, const AABB& box) const;
    AABB GetWorldBounds(BodyHandle body) const;
    /** The body's shape bounds in its centre-of-mass frame, which GetCenterOfMassTransform maps to world. */
    AABB GetLocalBounds(BodyHandle body) const;
    Mat4 GetCenterOfMassTransform(BodyHandle body) const;
    /** 0 once the body is gone; see BodyUserData. */
    uint64_t GetUserData(BodyHandle body) const;

    Vec3 GetPosition(BodyHandle body) const;
    Vec3 GetCenterOfMassPosition(BodyHandle body) const;
    Vec3 GetLinearVelocity(BodyHandle body) const;
    Vec3 GetAngularVelocity(BodyHandle body) const;
    BodyState GetBodyState(BodyHandle body) const;
    bool IsAwake(BodyHandle body) const;
    void Activate(BodyHandle body) const;
    uint32_t GetAwakeBodyCount() const;
    BodyCounts GetBodyCounts() const;
    /** Const: Jolt's locking body interface makes body mutators safe to call concurrently. */
    void AddImpulse(BodyHandle body, const Vec3& impulse) const;
    void AddTorque(BodyHandle body, const Vec3& torque) const;
    /** Turns a kinematic or dynamic body dynamic in place, awake and moving at linearVelocity. */
    void MakeDynamic(BodyHandle body, const Vec3& linearVelocity) const;
    /**
     * Turns a dynamic body kinematic in place, at rest.
     * @param body
     */
    void MakeKinematic(BodyHandle body) const;

    ConstraintHandle CreateConstraint(const ConstraintDesc& desc);
    void DestroyConstraint(ConstraintHandle constraint);
    bool IsConstraintAlive(ConstraintHandle constraint) const;
    void SetDistanceLimits(ConstraintHandle constraint, float minDistance, float maxDistance);
    /** Before the body is destroyed. */
    void DestroyConstraintsOnBody(BodyHandle body);

    bool CreateRope(const RopeDesc& desc, Core::Span<BodyHandle> links, Core::Span<ConstraintHandle> joints);
    ConstraintHandle PinRopeEnd(BodyHandle link, BodyHandle body, const Vec3& point, const Vec3& axis, bool bClamp);

    /**
     * Replaces the object layers' collision rules; layers past the end of `layers` collide with everything. Bodies already added keep the
     * broad phase of the `bStatic` they were added under.
     */
    void SetLayers(Core::Span<const LayerDesc> layers);

    /** Closest hit along origin + t * direction for t in [0, 1], skipping `ignore` and the layers in `ignoredLayers` (Layers::Bit). */
    bool CastRay(const Vec3& origin, const Vec3& direction, CastHit& hit, BodyHandle ignore = {}, uint32_t ignoredLayers = 0) const;
    /** As CastRay, sweeping a sphere. */
    bool CastSphere(float radius, const Vec3& origin, const Vec3& direction, CastHit& hit, BodyHandle ignore = {}, uint32_t ignoredLayers = 0) const;
    /** Bodies within maxSeparation of this body's shape, at most `capacity` of them. */
    Core::ArenaFixedVector<BodyTouch> QueryTouching(Core::Arena* arena, BodyHandle body, float maxSeparation, size_t capacity) const;

    /** Each body's lines carry its user data in stableId. */
    void DrawDebug(Core::ArenaVector<Core::DebugLine>* debugLines, const glm::vec3& cameraPos, bool bUseFilter, const DebugDrawSettings& settings);

    // Must be called before any Jolt allocation; safe to call from game DLL on load.
    static void RegisterAllocators(Core::MemoryManager& memoryManager);

private:
    Core::MemoryManager* memoryManager{};
    JoltWorld* jolt{};
};
} // Physics

#endif //WILL_ENGINE_PHYSICS_WORLD_H
