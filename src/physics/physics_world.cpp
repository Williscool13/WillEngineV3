//
// Created by William on 2025-12-25.
//

#include "physics_world.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/MassProperties.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseQuery.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/PulleyConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <fmt/format.h>
#include <glm/gtx/quaternion.hpp>
#include <spdlog/spdlog.h>

#include "jolt_world.h"
#include "physics_helpers.h"
#include "physics_layers.h"
#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "Jolt/Physics/Body/BodyCreationSettings.h"


#ifdef JPH_ENABLE_ASSERTS
static bool AssertFailedImpl(const char* inExpression, const char* inMessage, const char* inFile, uint32_t inLine)
{
    auto msg = Core::InlineString<512>::Format("JPH Assert Failed: %s | %s (%s:%u)", inExpression, inMessage, inFile, inLine);
    SPDLOG_ERROR("{}", msg.c_str());
    return true;
};
#endif

static void TraceImpl(const char* inFMT, ...)
{
    va_list args;
    va_start(args, inFMT);
    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), inFMT, args);
    va_end(args);

    SPDLOG_TRACE("[Jolt] {}", buffer);
}


// ---- Jolt custom allocator ----

static Core::MemoryManager* sPhysicsMemory = nullptr;

// Jolt uses JPH::Allocate/Free from multiple threads (requires thread-safe allocator).
// TempAllocatorImpl is single-threaded per-update.

// For SIMD-containing types (PhysicsSystem, MotionProperties, etc.), the custom allocator must return alignment that matches the type's alignof.
// For example, mGravity is stored in JPH::PhysicsSystem so it needs to be aligned.

static void* JoltAlloc(size_t size)
{
    return sPhysicsMemory->PhysicsAllocRaw(size, JPH_RVECTOR_ALIGNMENT);
}

static void* JoltRealloc(void* ptr, size_t, size_t newSize)
{
    return sPhysicsMemory->PhysicsRealloc(ptr, newSize, JPH_RVECTOR_ALIGNMENT);
}

static void JoltFree(void* ptr)
{
    sPhysicsMemory->PhysicsFree(ptr);
}

static void* JoltAlignedAlloc(size_t size, size_t alignment)
{
    return sPhysicsMemory->PhysicsAllocRaw(size, alignment);
}

static void JoltAlignedFree(void* ptr)
{
    sPhysicsMemory->PhysicsFree(ptr);
}

namespace Physics
{
using PhysicsHelpers::ToGLM;
using PhysicsHelpers::ToJolt;
using PhysicsHelpers::ToJoltR;
using PhysicsHelpers::ToHandle;

void PhysicsWorld::RegisterAllocators(Core::MemoryManager& memoryManager)
{
    sPhysicsMemory = &memoryManager;
    JPH::Allocate = JoltAlloc;
    JPH::Reallocate = JoltRealloc;
    JPH::Free = JoltFree;
    JPH::AlignedAllocate = JoltAlignedAlloc;
    JPH::AlignedFree = JoltAlignedFree;
}

void JoltWorld::RegisterPhysics() const
{
    PhysicsWorld::RegisterAllocators(*memoryManager);
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
}

void JoltWorld::UnregisterPhysics() const
{
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

JoltWorld::JoltWorld(Core::MemoryManager& memoryManager, enki::TaskScheduler* scheduler)
    : memoryManager(&memoryManager)
    , scheduler(scheduler)
    , tempAllocator(memoryManager.Virtual(), PHYSICS_TEMP_ALLOCATOR_RESERVE)
{
    RegisterPhysics();

    JPH::Trace = TraceImpl;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = AssertFailedImpl;)

    void* jobMem = memoryManager.PhysicsAllocRaw(sizeof(PhysicsJobSystem), 64);
    jobSystem = new(jobMem) PhysicsJobSystem(scheduler, MAX_PHYSICS_JOBS, 8);

    physicsSystem.Init(MAX_PHYSICS_BODIES, PHYSICS_BODY_MUTEX_COUNT,
                       MAX_BODY_PAIRS, MAX_CONTACT_CONSTRAINTS,
                       broadPhaseLayerInterface,
                       objectVsBroadPhaseLayerFilter,
                       objectLayerPairFilter);
    physicsSystem.SetBodyActivationListener(&bodyActivationListener);
    physicsSystem.SetContactListener(&contactListener);

    SPDLOG_INFO("Physics System initialized | Bodies: {} | Mutexes: {} | Body Pairs: {} | Contacts: {} | Jobs: {} | Barriers: 8",
                MAX_PHYSICS_BODIES, PHYSICS_BODY_MUTEX_COUNT, MAX_BODY_PAIRS, MAX_CONTACT_CONSTRAINTS, MAX_PHYSICS_JOBS);

#if JPH_DEBUG_RENDERER
    void* mem0 = memoryManager.PhysicsAllocRaw(sizeof(DebugRenderer), 64);
    debugRenderer = new(mem0) DebugRenderer();
    void* mem1 = memoryManager.PhysicsAllocRaw(sizeof(DebugDrawFilter), 64);
    debugDrawFilter = new(mem1) DebugDrawFilter(memoryManager);
#endif
}

JoltWorld::~JoltWorld()
{
#if JPH_DEBUG_RENDERER
    if (debugRenderer) {
        debugRenderer->~DebugRenderer();
        memoryManager->PhysicsFree(debugRenderer);
        debugRenderer = nullptr;
    }
    if (debugDrawFilter) {
        debugDrawFilter->~DebugDrawFilter();
        memoryManager->PhysicsFree(debugDrawFilter);
        debugDrawFilter = nullptr;
    }
#endif
    UnregisterPhysics();
};

void JoltWorld::Step(float deltaTime)
{
    const auto error = static_cast<uint32_t>(physicsSystem.Update(deltaTime, PHYSICS_COLLISION_STEPS, &tempAllocator, jobSystem));
    const uint32_t newErrors = error & ~reportedUpdateErrors;
    if (newErrors != 0) {
        reportedUpdateErrors |= newErrors;
        SPDLOG_WARN("[PhysicsWorld::Step] Jolt dropped work this step (first occurrence):{}{}{}; bodies may interpenetrate",
                    (newErrors & static_cast<uint32_t>(JPH::EPhysicsUpdateError::ManifoldCacheFull)) ? " manifold cache full" : "",
                    (newErrors & static_cast<uint32_t>(JPH::EPhysicsUpdateError::BodyPairCacheFull)) ? " body pair cache full" : "",
                    (newErrors & static_cast<uint32_t>(JPH::EPhysicsUpdateError::ContactConstraintsFull)) ? " contact constraints full" : "");
    }
}

#if JPH_DEBUG_RENDERER
static JPH::Color DebugShapeColorOf(const JPH::Body& body, DebugShapeColor mode)
{
    if (body.IsSensor()) { return JPH::Color::sYellow; }
    switch (mode) {
        case DebugShapeColor::Instance:
            return JPH::Color::sGetDistinctColor(body.GetID().GetIndex());
        case DebugShapeColor::Sleep:
            if (body.IsStatic()) { return JPH::Color::sGrey; }
            if (!body.IsActive()) { return JPH::Color::sRed; }
            return body.IsKinematic() ? JPH::Color::sGreen : JPH::Color::sYellow;
        case DebugShapeColor::MotionType:
            if (body.IsStatic()) { return JPH::Color::sGrey; }
            return body.IsKinematic() ? JPH::Color::sGreen : JPH::Color::sGetDistinctColor(body.GetID().GetIndex());
        case DebugShapeColor::ShapeType:
            return JPH::ShapeFunctions::sGet(body.GetShape()->GetSubType()).mColor;
        case DebugShapeColor::Island: {
            if (body.IsStatic()) { return JPH::Color::sGrey; }
            const uint32_t island = body.GetMotionProperties()->GetIslandIndexInternal();
            return island != JPH::Body::cInactiveIndex ? JPH::Color::sGetDistinctColor(island) : JPH::Color::sLightGrey;
        }
    }
    return JPH::Color::sBlack;
}

void JoltWorld::DrawDebugBody(const JPH::Body& body, const DebugDrawSettings& settings)
{
    debugRenderer->SetOwner(body.GetUserData());
    const JPH::Color color = DebugShapeColorOf(body, settings.shapeColor);
    const JPH::RMat44 com = body.GetCenterOfMassTransform();
    const JPH::Shape* shape = body.GetShape();

    if (settings.bSupportFunction) { shape->DrawGetSupportFunction(debugRenderer, com, JPH::Vec3::sOne(), color, false); }
    if (settings.bSupportingFace) { shape->DrawGetSupportingFace(debugRenderer, com, JPH::Vec3::sOne()); }
    if (settings.bShape) { shape->Draw(debugRenderer, com, JPH::Vec3::sOne(), color, false, true); }
    if (settings.bBounds) { debugRenderer->DrawWireBox(body.GetWorldSpaceBounds(), color); }
    if (settings.bCenterOfMass) { debugRenderer->DrawCoordinateSystem(com, 0.2f); }
    if (settings.bWorldTransform) { debugRenderer->DrawCoordinateSystem(body.GetWorldTransform(), 0.2f); }
    if (settings.bVelocity && !body.IsStatic()) {
        const JPH::RVec3 position = body.GetCenterOfMassPosition();
        debugRenderer->DrawArrow(position, position + body.GetLinearVelocity(), JPH::Color::sGreen, 0.1f);
        debugRenderer->DrawArrow(position, position + body.GetAngularVelocity(), JPH::Color::sRed, 0.1f);
    }
    if (settings.bMassAndInertia && body.IsDynamic()) {
        const JPH::MotionProperties* motion = body.GetMotionProperties();
        if (motion->GetInverseMass() > 0.0f && !JPH::Vec3::sEquals(motion->GetInverseInertiaDiagonal(), JPH::Vec3::sZero()).TestAnyXYZTrue()) {
            const JPH::Vec3 boxSize = JPH::MassProperties::sGetEquivalentSolidBoxSize(1.0f / motion->GetInverseMass(), motion->GetInverseInertiaDiagonal().Reciprocal());
            debugRenderer->DrawWireBox(com * JPH::Mat44::sRotation(motion->GetInertiaRotation()), JPH::AABox(-0.5f * boxSize, 0.5f * boxSize), JPH::Color::sOrange);
        }
    }
}
#endif

void JoltWorld::DrawDebug(Core::ArenaVector<Core::DebugLine>* debugLines, const glm::vec3& cameraPos, bool bUseFilter, const DebugDrawSettings& settings)
{
#if JPH_DEBUG_RENDERER
    debugRenderer->SetDebugLines(debugLines, cameraPos);

    physicsSystem.GetBodies(debugDrawBodies);
    const JPH::BodyLockInterfaceLocking& locks = physicsSystem.GetBodyLockInterface();
    for (const JPH::BodyID id : debugDrawBodies) {
        const JPH::BodyLockRead lock(locks, id);
        if (!lock.Succeeded()) { continue; }
        const JPH::Body& body = lock.GetBody();
        if (!body.IsInBroadPhase() || (bUseFilter && !debugDrawFilter->ShouldDraw(body))) { continue; }
        DrawDebugBody(body, settings);
    }
    debugRenderer->SetOwner(0);
    for (const ConstraintEntry& entry : constraints) {
        const JPH::TwoBodyConstraint* constraint = entry.constraint.GetPtr();
        if (!constraint || !entry.bDebugDraw) { continue; }
        if (constraint->GetSubType() != JPH::EConstraintSubType::Fixed) {
            constraint->DrawConstraint(debugRenderer);
            continue;
        }
        const JPH::Body* body1 = constraint->GetBody1();
        const JPH::Body* body2 = constraint->GetBody2();
        if (body1 != &JPH::Body::sFixedToWorld) {
            debugRenderer->DrawLine(body1->GetCenterOfMassPosition(), body1->GetCenterOfMassTransform() * constraint->GetConstraintToBody1Matrix().GetTranslation(), JPH::Color::sGreen);
        }
        if (body2 != &JPH::Body::sFixedToWorld) {
            debugRenderer->DrawLine(body2->GetCenterOfMassPosition(), body2->GetCenterOfMassTransform() * constraint->GetConstraintToBody2Matrix().GetTranslation(), JPH::Color::sBlue);
        }
    }
#endif
}

ConstraintHandle JoltWorld::AddConstraint(JPH::TwoBodyConstraint* constraint, bool bDebugDraw, bool bActivate)
{
    const ConstraintHandle handle = constraintHandles.Add();
    if (!handle.IsValid()) {
        SPDLOG_WARN("[PhysicsWorld] More than {} constraints; the rest are dropped", MAX_PHYSICS_CONSTRAINTS);
        delete constraint;
        return handle;
    }
    constraints[handle.index] = {.constraint = constraint, .handle = handle, .bDebugDraw = bDebugDraw};
    LinkConstraint(handle.index);
    physicsSystem.AddConstraint(constraint);
    if (bActivate) { physicsSystem.GetBodyInterface().ActivateConstraint(constraint); }
    return handle;
}

void JoltWorld::RemoveConstraint(ConstraintHandle handle)
{
    if (!constraintHandles.IsValid(handle)) { return; }
    ConstraintEntry& entry = constraints[handle.index];
    physicsSystem.GetBodyInterface().ActivateConstraint(entry.constraint);
    physicsSystem.RemoveConstraint(entry.constraint);
    UnlinkConstraint(handle.index);
    entry = {};
    constraintHandles.Remove(handle);
}

JPH::TwoBodyConstraint* JoltWorld::GetConstraint(ConstraintHandle handle) const
{
    return constraintHandles.IsValid(handle) ? constraints[handle.index].constraint.GetPtr() : nullptr;
}

static JPH::BodyID ConstraintBody(const JPH::TwoBodyConstraint& constraint, uint32_t side)
{
    return side == 0 ? constraint.GetBody1()->GetID() : constraint.GetBody2()->GetID();
}

uint32_t JoltWorld::SideOnBody(uint32_t slot, uint32_t bodyIndex) const
{
    const JPH::BodyID body1 = ConstraintBody(*constraints[slot].constraint, 0);
    return !body1.IsInvalid() && body1.GetIndex() == bodyIndex ? 0 : 1;
}

void JoltWorld::LinkConstraint(uint32_t slot)
{
    const JPH::TwoBodyConstraint& constraint = *constraints[slot].constraint;
    for (uint32_t side = 0; side < 2; ++side) {
        const JPH::BodyID body = ConstraintBody(constraint, side);
        if (body.IsInvalid() || (side == 1 && body == ConstraintBody(constraint, 0))) { continue; }
        const uint32_t head = bodyConstraints[body.GetIndex()];
        constraints[slot].nextOnBody[side] = head;
        constraints[slot].prevOnBody[side] = 0;
        if (head != 0) { constraints[head - 1].prevOnBody[SideOnBody(head - 1, body.GetIndex())] = slot + 1; }
        bodyConstraints[body.GetIndex()] = slot + 1;
    }
}

void JoltWorld::UnlinkConstraint(uint32_t slot)
{
    const JPH::TwoBodyConstraint& constraint = *constraints[slot].constraint;
    for (uint32_t side = 0; side < 2; ++side) {
        const JPH::BodyID body = ConstraintBody(constraint, side);
        if (body.IsInvalid() || (side == 1 && body == ConstraintBody(constraint, 0))) { continue; }
        const uint32_t prev = constraints[slot].prevOnBody[side];
        const uint32_t next = constraints[slot].nextOnBody[side];
        if (prev != 0) { constraints[prev - 1].nextOnBody[SideOnBody(prev - 1, body.GetIndex())] = next; }
        else { bodyConstraints[body.GetIndex()] = next; }
        if (next != 0) { constraints[next - 1].prevOnBody[SideOnBody(next - 1, body.GetIndex())] = prev; }
    }
}

void JoltWorld::RemoveConstraintsOnBody(const JPH::BodyID& body)
{
    if (body.IsInvalid()) { return; }
    while (bodyConstraints[body.GetIndex()] != 0) { RemoveConstraint(constraints[bodyConstraints[body.GetIndex()] - 1].handle); }
}

PhysicsWorld::PhysicsWorld(Core::MemoryManager& memoryManager, enki::TaskScheduler* scheduler)
    : memoryManager(&memoryManager)
{
    void* mem = memoryManager.PhysicsAllocRaw(sizeof(JoltWorld), std::max(alignof(JoltWorld), size_t{64}));
    jolt = new(mem) JoltWorld(memoryManager, scheduler);
}

PhysicsWorld::~PhysicsWorld()
{
    jolt->~JoltWorld();
    memoryManager->PhysicsFree(jolt);
    jolt = nullptr;
}

void PhysicsWorld::Step(float deltaTime)
{
    jolt->Step(deltaTime);
}

void PhysicsWorld::ClearCollisionEvents()
{
    jolt->ClearCollisionEvents();
}

void PhysicsWorld::ClearActivationEvents()
{
    jolt->ClearActivationEvents();
}

void PhysicsWorld::DrawDebug(Core::ArenaVector<Core::DebugLine>* debugLines, const glm::vec3& cameraPos, bool bUseFilter, const DebugDrawSettings& settings)
{
    jolt->DrawDebug(debugLines, cameraPos, bUseFilter, settings);
}

Core::ArenaFixedVector<BodyHandle> PhysicsWorld::QueryBodiesInBox(Core::Arena* arena, const AABB& box) const
{
    JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> collector;
    jolt->GetPhysicsSystem().GetBroadPhaseQuery().CollideAABox(ToJolt(box), collector);
    auto bodies = Core::ArenaFixedVector<BodyHandle>(arena, std::max(collector.mHits.size(), size_t{1}));
    for (const JPH::BodyID& id : collector.mHits) { bodies.PushBack(ToHandle(id)); }
    return bodies;
}

AABB PhysicsWorld::GetWorldBounds(BodyHandle body) const
{
    return ToGLM(jolt->GetBodyInterface().GetTransformedShape(ToJolt(body)).GetWorldSpaceBounds());
}

AABB PhysicsWorld::GetLocalBounds(BodyHandle body) const
{
    const JPH::RefConst<JPH::Shape> shape = jolt->GetBodyInterface().GetShape(ToJolt(body));
    return shape ? ToGLM(shape->GetLocalBounds()) : AABB{};
}

Mat4 PhysicsWorld::GetCenterOfMassTransform(BodyHandle body) const
{
    return ToGLM(jolt->GetBodyInterface().GetCenterOfMassTransform(ToJolt(body)));
}

uint64_t PhysicsWorld::GetUserData(BodyHandle body) const
{
    return jolt->GetBodyInterface().GetUserData(ToJolt(body));
}

Vec3 PhysicsWorld::GetPosition(BodyHandle body) const
{
    return ToGLM(jolt->GetBodyInterface().GetPosition(ToJolt(body)));
}

Vec3 PhysicsWorld::GetCenterOfMassPosition(BodyHandle body) const
{
    return ToGLM(jolt->GetBodyInterface().GetCenterOfMassPosition(ToJolt(body)));
}

Vec3 PhysicsWorld::GetLinearVelocity(BodyHandle body) const
{
    return ToGLM(jolt->GetBodyInterface().GetLinearVelocity(ToJolt(body)));
}

Vec3 PhysicsWorld::GetAngularVelocity(BodyHandle body) const
{
    return ToGLM(jolt->GetBodyInterface().GetAngularVelocity(ToJolt(body)));
}

BodyState PhysicsWorld::GetBodyState(BodyHandle body) const
{
    const JPH::BodyInterface& bodyInterface = jolt->GetBodyInterface();
    const JPH::BodyID id = ToJolt(body);
    const JPH::EMotionType motionType = bodyInterface.GetMotionType(id);
    return {
        .motionType = motionType == JPH::EMotionType::Static ? MotionType::Static : motionType == JPH::EMotionType::Kinematic ? MotionType::Kinematic : MotionType::Dynamic,
        .objectLayer = bodyInterface.GetObjectLayer(id),
        .bAwake = bodyInterface.IsActive(id),
        .linearVelocity = ToGLM(bodyInterface.GetLinearVelocity(id)),
        .angularVelocity = ToGLM(bodyInterface.GetAngularVelocity(id)),
    };
}

bool PhysicsWorld::IsAwake(BodyHandle body) const
{
    return jolt->GetBodyInterface().IsActive(ToJolt(body));
}

void PhysicsWorld::Activate(BodyHandle body) const
{
    jolt->GetBodyInterface().ActivateBody(ToJolt(body));
}

uint32_t PhysicsWorld::GetAwakeBodyCount() const
{
    return jolt->GetPhysicsSystem().GetNumActiveBodies(JPH::EBodyType::RigidBody);
}

BodyCounts PhysicsWorld::GetBodyCounts() const
{
    const JPH::BodyManager::BodyStats stats = jolt->GetPhysicsSystem().GetBodyStats();
    return {
        .total = stats.mNumBodies,
        .staticBodies = stats.mNumBodiesStatic,
        .kinematic = stats.mNumBodiesKinematic,
        .kinematicAwake = stats.mNumActiveBodiesKinematic,
        .dynamic = stats.mNumBodiesDynamic,
        .dynamicAwake = stats.mNumActiveBodiesDynamic,
    };
}

void PhysicsWorld::AddImpulse(BodyHandle body, const Vec3& impulse) const
{
    jolt->GetBodyInterface().AddImpulse(ToJolt(body), ToJolt(impulse));
}

void PhysicsWorld::AddTorque(BodyHandle body, const Vec3& torque) const
{
    jolt->GetBodyInterface().AddTorque(ToJolt(body), ToJolt(torque));
}

void PhysicsWorld::MakeDynamic(BodyHandle body, const Vec3& linearVelocity) const
{
    JPH::BodyInterface& bodyInterface = jolt->GetBodyInterface();
    bodyInterface.SetMotionType(ToJolt(body), JPH::EMotionType::Dynamic, JPH::EActivation::Activate);
    bodyInterface.SetLinearVelocity(ToJolt(body), ToJolt(linearVelocity));
}

void PhysicsWorld::MakeKinematic(BodyHandle body) const
{
    JPH::BodyInterface& bodyInterface = jolt->GetBodyInterface();
    bodyInterface.SetMotionType(ToJolt(body), JPH::EMotionType::Kinematic, JPH::EActivation::DontActivate);
    bodyInterface.SetLinearAndAngularVelocity(ToJolt(body), JPH::Vec3::sZero(), JPH::Vec3::sZero());
}

ConstraintHandle PhysicsWorld::CreateConstraint(const ConstraintDesc& desc)
{
    constexpr float DRAW_SIZE = 0.2f;
    if (!desc.bodyA.IsValid() || desc.bodyA == desc.bodyB) { return ConstraintHandle::INVALID; }
    const JPH::BodyID bodyA = ToJolt(desc.bodyA);
    const JPH::BodyID bodyB = desc.bodyB.IsValid() ? ToJolt(desc.bodyB) : JPH::BodyID{};
    const JPH::RVec3 point = ToJoltR(desc.point);
    const JPH::Vec3 axis = ToJolt(glm::normalize(desc.axis));
    const JPH::Vec3 normal = ToJolt(glm::normalize(desc.normal));
    const float limitMin = std::min(desc.limitMin, 0.0f);
    const float limitMax = std::max(desc.limitMax, 0.0f);

    JPH::Ref<JPH::TwoBodyConstraintSettings> settings;
    switch (desc.type) {
        case ConstraintType::Fixed: {
            auto* fixed = new JPH::FixedConstraintSettings();
            fixed->mPoint1 = fixed->mPoint2 = point;
            fixed->mAxisX1 = fixed->mAxisX2 = normal;
            fixed->mAxisY1 = fixed->mAxisY2 = axis;
            settings = fixed;
            break;
        }
        case ConstraintType::Point: {
            auto* pointSettings = new JPH::PointConstraintSettings();
            pointSettings->mPoint1 = pointSettings->mPoint2 = point;
            settings = pointSettings;
            break;
        }
        case ConstraintType::Hinge: {
            auto* hinge = new JPH::HingeConstraintSettings();
            hinge->mPoint1 = hinge->mPoint2 = point;
            hinge->mHingeAxis1 = hinge->mHingeAxis2 = axis;
            hinge->mNormalAxis1 = hinge->mNormalAxis2 = normal;
            if (desc.bLimits) {
                hinge->mLimitsMin = std::max(limitMin, -JPH::JPH_PI);
                hinge->mLimitsMax = std::min(limitMax, JPH::JPH_PI);
            }
            hinge->mMotorSettings = JPH::MotorSettings(desc.motorFrequency, desc.motorDamping);
            settings = hinge;
            break;
        }
        case ConstraintType::Slider: {
            auto* slider = new JPH::SliderConstraintSettings();
            slider->mPoint1 = slider->mPoint2 = point;
            slider->mSliderAxis1 = slider->mSliderAxis2 = axis;
            slider->mNormalAxis1 = slider->mNormalAxis2 = normal;
            if (desc.bLimits) {
                slider->mLimitsMin = limitMin;
                slider->mLimitsMax = limitMax;
            }
            slider->mMotorSettings = JPH::MotorSettings(desc.motorFrequency, desc.motorDamping);
            settings = slider;
            break;
        }
        case ConstraintType::Pulley: {
            auto* pulley = new JPH::PulleyConstraintSettings();
            pulley->mBodyPoint1 = ToJoltR(desc.pulleyBodyPointA);
            pulley->mBodyPoint2 = ToJoltR(desc.pulleyBodyPointB);
            pulley->mFixedPoint1 = ToJoltR(desc.pulleyFixedA);
            pulley->mFixedPoint2 = ToJoltR(desc.pulleyFixedB);
            pulley->mRatio = desc.pulleyRatio;
            pulley->mMinLength = desc.pulleyMinLength;
            pulley->mMaxLength = desc.pulleyMaxLength;
            settings = pulley;
            break;
        }
        case ConstraintType::Distance: {
            auto* distance = new JPH::DistanceConstraintSettings();
            distance->mPoint1 = point;
            distance->mPoint2 = ToJoltR(desc.distancePointB);
            distance->mMinDistance = std::max(desc.distanceMin, 0.0f);
            distance->mMaxDistance = desc.distanceMax;
            settings = distance;
            break;
        }
    }
    settings->mDrawConstraintSize = DRAW_SIZE;

    const bool bMeasureA = desc.type == ConstraintType::Hinge || desc.type == ConstraintType::Slider;
    JPH::TwoBodyConstraint* constraint = bMeasureA ? jolt->GetBodyInterface().CreateConstraint(settings, bodyB, bodyA) : jolt->GetBodyInterface().CreateConstraint(settings, bodyA, bodyB);
    if (!constraint) { return ConstraintHandle::INVALID; }
    if (desc.motorFrequency > 0.0f) {
        if (desc.type == ConstraintType::Hinge) {
            auto* hinge = static_cast<JPH::HingeConstraint*>(constraint);
            hinge->SetMotorState(JPH::EMotorState::Position);
            hinge->SetTargetAngle(desc.motorTarget);
        }
        else if (desc.type == ConstraintType::Slider) {
            auto* slider = static_cast<JPH::SliderConstraint*>(constraint);
            slider->SetMotorState(JPH::EMotorState::Position);
            slider->SetTargetPosition(desc.motorTarget);
        }
    }
    return jolt->AddConstraint(constraint, desc.bDebugDraw);
}

void PhysicsWorld::DestroyConstraint(ConstraintHandle constraint)
{
    jolt->RemoveConstraint(constraint);
}

bool PhysicsWorld::IsConstraintAlive(ConstraintHandle constraint) const
{
    return jolt->GetConstraint(constraint) != nullptr;
}

void PhysicsWorld::SetDistanceLimits(ConstraintHandle constraint, float minDistance, float maxDistance)
{
    JPH::TwoBodyConstraint* joint = jolt->GetConstraint(constraint);
    if (!joint || joint->GetSubType() != JPH::EConstraintSubType::Distance) { return; }
    static_cast<JPH::DistanceConstraint*>(joint)->SetDistance(minDistance, maxDistance);
    for (const JPH::Body* body : {joint->GetBody1(), joint->GetBody2()}) {
        if (!body->IsStatic()) { jolt->GetBodyInterface().ActivateBody(body->GetID()); }
    }
}

void PhysicsWorld::DestroyConstraintsOnBody(BodyHandle body)
{
    jolt->RemoveConstraintsOnBody(ToJolt(body));
}

static void DestroyLinks(JoltWorld& jolt, Core::Span<BodyHandle> links, size_t count)
{
    JPH::BodyInterface& bodies = jolt.GetBodyInterface();
    for (size_t i = 0; i < count; ++i) {
        jolt.RemoveConstraintsOnBody(ToJolt(links[i]));
        bodies.RemoveBody(ToJolt(links[i]));
        bodies.DestroyBody(ToJolt(links[i]));
        links[i] = {};
    }
}

static constexpr uint32_t ROPE_VELOCITY_STEPS = 16;
static constexpr uint32_t ROPE_POSITION_STEPS = 6;
static constexpr float ROPE_MAX_TWIST = 0.1f;
static constexpr float ROPE_END_CONE = 0.03f;
static constexpr uint32_t ROPE_NEIGHBOUR_SKIP = 2;

static Vec3 PlaneAxis(const Vec3& axis)
{
    return glm::normalize(glm::cross(axis, std::abs(axis.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f)));
}

static JPH::SwingTwistConstraintSettings* RopeSwing(const Vec3& point1, const Vec3& point2, const Vec3& in, const Vec3& out, float cone)
{
    const Vec3 plane = PlaneAxis(in);
    auto* swing = new JPH::SwingTwistConstraintSettings();
    swing->mPosition1 = ToJoltR(point1);
    swing->mPosition2 = ToJoltR(point2);
    swing->mTwistAxis1 = ToJolt(out);
    swing->mPlaneAxis1 = ToJolt(glm::rotation(in, out) * plane);
    swing->mTwistAxis2 = ToJolt(in);
    swing->mPlaneAxis2 = ToJolt(plane);
    swing->mNormalHalfConeAngle = swing->mPlaneHalfConeAngle = cone;
    swing->mTwistMinAngle = -ROPE_MAX_TWIST;
    swing->mTwistMaxAngle = ROPE_MAX_TWIST;
    return swing;
}

static JPH::Ref<JPH::TwoBodyConstraintSettings> RopeEnd(const Vec3& linkPoint, const Vec3& anchor, const Vec3& axis, bool bClamp)
{
    JPH::Ref<JPH::TwoBodyConstraintSettings> settings;
    if (bClamp) { settings = RopeSwing(linkPoint, anchor, axis, axis, ROPE_END_CONE); }
    else {
        auto* point = new JPH::PointConstraintSettings();
        point->mPoint1 = ToJoltR(linkPoint);
        point->mPoint2 = ToJoltR(anchor);
        settings = point;
    }
    settings->mNumVelocityStepsOverride = ROPE_VELOCITY_STEPS;
    settings->mNumPositionStepsOverride = ROPE_POSITION_STEPS;
    return settings;
}

ConstraintHandle PhysicsWorld::PinRopeEnd(BodyHandle link, BodyHandle body, const Vec3& point, const Vec3& axis, bool bClamp)
{
    JPH::TwoBodyConstraint* constraint = jolt->GetBodyInterface().CreateConstraint(RopeEnd(point, point, axis, bClamp), ToJolt(link), body.IsValid() ? ToJolt(body) : JPH::BodyID{});
    return constraint ? jolt->AddConstraint(constraint, false, true) : ConstraintHandle::INVALID;
}

bool PhysicsWorld::CreateRope(const RopeDesc& desc, Core::Span<BodyHandle> links, Core::Span<ConstraintHandle> joints)
{
    if (desc.points.Size() < 2) { return false; }
    const size_t count = desc.points.Size() - 1;
    if (links.Size() < count || joints.Size() < count + 1) { return false; }

    const auto axis = [&](size_t i) {
        const Vec3 span = desc.points[i + 1] - desc.points[i];
        const float length = glm::length(span);
        return length > 1e-5f ? span / length : Vec3(0.0f, 1.0f, 0.0f);
    };

    JPH::BodyInterface& bodies = jolt->GetBodyInterface();
    const float linkMass = std::max(desc.mass / static_cast<float>(count), 0.001f);
    const auto subGroups = static_cast<JPH::CollisionGroup::SubGroupID>(count);
    JPH::Ref<JPH::GroupFilterTable> neighbours = new JPH::GroupFilterTable(subGroups);
    for (JPH::CollisionGroup::SubGroupID a = 0; a < subGroups; ++a) {
        for (uint32_t step = 1; step <= ROPE_NEIGHBOUR_SKIP; ++step) {
            if (a + step < subGroups) { neighbours->DisableCollision(a, a + step); }
            else if (desc.bLoop && (a + step) % subGroups != a) { neighbours->DisableCollision(a, (a + step) % subGroups); }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const Vec3 span = desc.points[i + 1] - desc.points[i];
        const auto* shape = new JPH::CapsuleShape(std::max(0.5f * glm::length(span) - desc.radius, 0.001f), desc.radius);
        JPH::BodyCreationSettings settings(shape, ToJoltR(desc.points[i] + 0.5f * span), ToJolt(glm::normalize(glm::rotation(Vec3(0.0f, 1.0f, 0.0f), axis(i)))), JPH::EMotionType::Dynamic, desc.layer);
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = linkMass;
        settings.mLinearDamping = desc.damping;
        settings.mAngularDamping = 5.0f * desc.damping;
        settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
        settings.mCollisionGroup = JPH::CollisionGroup(neighbours, desc.collisionGroup, static_cast<JPH::CollisionGroup::SubGroupID>(i));
        const JPH::BodyID body = bodies.CreateAndAddBody(settings, desc.bAwake ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        if (body.IsInvalid()) {
            DestroyLinks(*jolt, links, i);
            return false;
        }
        links[i] = ToHandle(body);
    }

    for (size_t i = 0; i <= count; ++i) {
        const bool bClosing = i == count && desc.bLoop && count > 1;
        const bool bInner = (i > 0 && i < count) || bClosing;
        if ((i > 0 && i < count && (desc.cutJoints >> (i - 1) & 1)) || (i == 0 && !desc.bPinA) || (i == count && !desc.bPinB && !bClosing)) {
            joints[i] = ConstraintHandle::INVALID;
            continue;
        }
        const float cone = desc.maxBend > 0.0f ? std::min(desc.maxBend, JPH::JPH_PI) : JPH::JPH_PI;
        JPH::Ref<JPH::TwoBodyConstraintSettings> settings;
        if (bInner) {
            settings = RopeSwing(desc.points[bClosing ? 0 : i], desc.points[i], axis(i - 1), axis(bClosing ? 0 : i), bClosing ? ROPE_END_CONE : cone);
            settings->mNumVelocityStepsOverride = ROPE_VELOCITY_STEPS;
            settings->mNumPositionStepsOverride = ROPE_POSITION_STEPS;
        }
        else if (i == 0) { settings = RopeEnd(desc.points[0], desc.anchorA, axis(0), desc.bClampA); }
        else { settings = RopeEnd(desc.points[count], desc.anchorB, axis(count - 1), desc.bClampB); }
        const JPH::BodyID link = ToJolt(links[bClosing ? 0 : std::min(i, count - 1)]);
        const BodyHandle other = bClosing ? links[count - 1] : i == 0 ? desc.bodyA : i == count ? desc.bodyB : links[i - 1];
        JPH::TwoBodyConstraint* constraint = bodies.CreateConstraint(settings, link, other.IsValid() ? ToJolt(other) : JPH::BodyID{});
        joints[i] = constraint ? jolt->AddConstraint(constraint, false, desc.bAwake) : ConstraintHandle::INVALID;
        if (!joints[i].IsValid()) {
            DestroyLinks(*jolt, links, count);
            return false;
        }
    }

    if (desc.poses.Size() == count) {
        for (size_t i = 0; i < count; ++i) {
            const BodyPose& pose = desc.poses[i];
            const JPH::BodyID body = ToJolt(links[i]);
            bodies.SetPositionAndRotation(body, ToJoltR(pose.position), ToJolt(pose.rotation), JPH::EActivation::DontActivate);
            if (pose.bAwake) {
                bodies.ActivateBody(body);
                bodies.SetLinearAndAngularVelocity(body, ToJolt(pose.linearVelocity), ToJolt(pose.angularVelocity));
            }
        }
    }
    return true;
}

class IgnoredLayersFilter final : public JPH::ObjectLayerFilter
{
public:
    explicit IgnoredLayersFilter(uint32_t ignored) : ignored(ignored) {}

    bool ShouldCollide(JPH::ObjectLayer layer) const override { return (ignored & Layers::Bit(layer)) == 0; }

private:
    uint32_t ignored;
};

void PhysicsWorld::SetLayers(Core::Span<const LayerDesc> layers)
{
    jolt->SetLayers(layers);
}

bool PhysicsWorld::CastRay(const Vec3& origin, const Vec3& direction, CastHit& hit, BodyHandle ignore, uint32_t ignoredLayers) const
{
    const JPH::RRayCast ray{ToJoltR(origin), ToJolt(direction)};
    JPH::RayCastResult result;
    const IgnoredLayersFilter layerFilter(ignoredLayers);
    const JPH::IgnoreSingleBodyFilter bodyFilter(ToJolt(ignore));
    if (!jolt->GetPhysicsSystem().GetNarrowPhaseQuery().CastRay(ray, result, {}, layerFilter, bodyFilter)) { return false; }
    hit = {result.mFraction, ToHandle(result.mBodyID)};
    const JPH::BodyLockRead lock(jolt->GetPhysicsSystem().GetBodyLockInterface(), result.mBodyID);
    if (lock.Succeeded()) { hit.normal = ToGLM(lock.GetBody().GetWorldSpaceSurfaceNormal(result.mSubShapeID2, ray.GetPointOnRay(result.mFraction))); }
    return true;
}

bool PhysicsWorld::CastSphere(float radius, const Vec3& origin, const Vec3& direction, CastHit& hit, BodyHandle ignore, uint32_t ignoredLayers) const
{
    JPH::SphereShape sphere(radius);
    sphere.SetEmbedded();
    const JPH::RShapeCast cast(&sphere, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(ToJoltR(origin)), ToJolt(direction));
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    const IgnoredLayersFilter layerFilter(ignoredLayers);
    const JPH::IgnoreSingleBodyFilter bodyFilter(ToJolt(ignore));
    jolt->GetPhysicsSystem().GetNarrowPhaseQuery().CastShape(cast, {}, JPH::RVec3::sZero(), collector, {}, layerFilter, bodyFilter);
    if (!collector.HadHit()) { return false; }
    hit = {collector.mHit.mFraction, ToHandle(collector.mHit.mBodyID2)};
    return true;
}

Core::ArenaFixedVector<BodyTouch> PhysicsWorld::QueryTouching(Core::Arena* arena, BodyHandle body, float maxSeparation, size_t capacity) const
{
    constexpr size_t MAX_SUB_SHAPES = 16;
    struct Touch
    {
        BodyTouch touch;
        Core::InlineVector<JPH::SubShapeID, MAX_SUB_SHAPES> subShapes{};
    };

    const JPH::BodyID id = ToJolt(body);
    const JPH::TransformedShape shape = jolt->GetBodyInterface().GetTransformedShape(id);
    JPH::CollideShapeSettings settings;
    settings.mMaxSeparationDistance = maxSeparation;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    const JPH::IgnoreSingleBodyFilter ignoreSelf(id);
    jolt->GetPhysicsSystem().GetNarrowPhaseQuery().CollideShape(shape.mShape, shape.GetShapeScale(), shape.GetCenterOfMassTransform(), settings,
                                                                shape.GetCenterOfMassTransform().GetTranslation(), collector, {}, {}, ignoreSelf);

    auto touches = Core::ArenaFixedVector<Touch>(arena, std::max(capacity, size_t{1}));
    for (const JPH::CollideShapeResult& hit : collector.mHits) {
        const BodyHandle other = ToHandle(hit.mBodyID2);
        Touch* touch = nullptr;
        for (Touch& t : touches) {
            if (t.touch.body == other) { touch = &t; }
        }
        if (!touch) {
            if (touches.Size() >= capacity) { continue; }
            touches.PushBack({.touch = {.body = other}});
            touch = &touches[touches.Size() - 1];
        }
        if (!touch->subShapes.Contains(hit.mSubShapeID2) && !touch->subShapes.IsFull()) { touch->subShapes.PushBack(hit.mSubShapeID2); }
        ++touch->touch.contacts;
        touch->touch.maxPenetration = std::max(touch->touch.maxPenetration, hit.mPenetrationDepth);
    }

    auto out = Core::ArenaFixedVector<BodyTouch>(arena, std::max(touches.Size(), size_t{1}));
    for (Touch& t : touches) {
        t.touch.subShapes = static_cast<uint32_t>(t.subShapes.Size());
        out.PushBack(t.touch);
    }
    return out;
}
} // Physics
