//
// Created by William on 2026-01-30.
//

#ifndef WILL_ENGINE_PHYSICS_COMPONENTS_H
#define WILL_ENGINE_PHYSICS_COMPONENTS_H

#include <glm/glm.hpp>
#include <glm/detail/type_quat.hpp>
#include <entt/entt.hpp>

#include "core/types/transform.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "core/reflection/reflection.h"


namespace Engine::Component
{
/** Physics state. Interpolate w/ physics alpha for smooth physics*/
struct DynamicPhysicsBodyRuntime
{
    static constexpr const char* COMPONENT_NAME = "DynamicPhysicsBodyRuntime";

    glm::vec3 previousPosition{};
    glm::quat previousRotation{};
    glm::vec3 currentPosition{};
    glm::quat currentRotation{};

    static void SerializeRuntime(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity, Core::TextWriter& w);
    static void DeserializeRuntime(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Core::TextReader& r);
};

/** The rendered pose between the last two physics steps; alpha is EngineState::physics.interpolationAlpha. */
void InterpolatedPose(const DynamicPhysicsBodyRuntime& physics, float alpha, glm::vec3& outTranslation, glm::quat& outRotation);

/** ComputeWorldTransform with physics bodies, and everything under them, at their rendered pose. */
Transform ComputeInterpolatedWorldTransform(const Engine::SystemRegistry& registry, entt::entity entity, float alpha);

struct TeleportPhysicsTransformRequest
{
    static constexpr const char* COMPONENT_NAME = "TeleportPhysicsTransformRequest";
};

struct StaticFollowWarnedFlag
{
    static constexpr const char* COMPONENT_NAME = "StaticFollowWarnedFlag";
};

struct DirtyKinematicPhysicsTransformRequest
{
    static constexpr const char* COMPONENT_NAME = "DirtyKinematicPhysicsTransformRequest";
};

struct MovingKinematicFlag
{
    static constexpr const char* COMPONENT_NAME = "MovingKinematicFlag";
};

struct PhysicsMeshRequest
{
    static constexpr const char* COMPONENT_NAME = "PhysicsMeshRequest";
};

struct PhysicsMeshLoadingFlag
{
    static constexpr const char* COMPONENT_NAME = "PhysicsMeshLoadingFlag";
};

struct PhysicsShapeCreationRequest
{
    static constexpr const char* COMPONENT_NAME = "PhysicsShapeCreationRequest";
};

struct PhysicsBodyCreationRequest
{
    static constexpr const char* COMPONENT_NAME = "PhysicsBodyCreationRequest";
};

struct SetVelocityRequest
{
    static constexpr const char* COMPONENT_NAME = "SetVelocityRequest";

    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
};

struct PhysicsSleepRequest
{
    static constexpr const char* COMPONENT_NAME = "PhysicsSleepRequest";
};

struct DrawPhysicsDebugTag
{
    static constexpr const char* COMPONENT_NAME = "DrawPhysicsDebugTag";
};

/** Moves whatever touches the body along its surface; the body itself stays put. Circular turns about the local axis through the origin, speed measured at referenceRadius. */
struct ConveyorComponent
{
    static constexpr const char* COMPONENT_NAME = "ConveyorComponent";

    enum class Mode : uint32_t
    {
        Linear = 0,
        Circular = 1,
    };

    Mode mode{Mode::Linear};
    glm::vec3 direction{1.0f, 0.0f, 0.0f};
    glm::vec3 axis{0.0f, 1.0f, 0.0f};
    float speed{1.0f};
    float referenceRadius{1.0f};
    bool bEnabled{true};

    WILL_REFLECT(ConveyorComponent,
        WILL_FIELD(mode),
        WILL_FIELD(direction),
        WILL_FIELD(axis),
        WILL_FIELD(speed, .speed = 0.05f),
        WILL_FIELD(referenceRadius, .min = 0.01f, .speed = 0.05f),
        WILL_FIELD(bEnabled))

    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};

/** Stops an enabled conveyor at runtime without touching its authored bEnabled. */
struct ConveyorHaltedFlag
{
    static constexpr const char* COMPONENT_NAME = "ConveyorHaltedFlag";
};
}

#endif //WILL_ENGINE_PHYSICS_COMPONENTS_H
