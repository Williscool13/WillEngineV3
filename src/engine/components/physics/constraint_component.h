//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_CONSTRAINT_COMPONENT_H
#define WILL_ENGINE_CONSTRAINT_COMPONENT_H

#include <glm/glm.hpp>
#include <glm/detail/type_quat.hpp>
#include <entt/entt.hpp>

#include "core/reflection/reflection.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"
#include "engine/core/entity_ref.h"
#include "physics/body_handle.h"
#include "physics/physics_world.h"

namespace Engine::Component
{
enum class ConstraintReattach : uint32_t
{
    None = 0,
    Both = 1,
    EndA = 2,
    EndB = 3,
};

/**
 * Unset bodyB is the world. The entity transform is the joint frame: +Y hinge/slider axis, +X normal.
 * Distance: a rope from the frame origin on A to `distanceEnd` (frame space) on B; distanceMax -1 takes the length at creation.
 * bFreezeAtMin: a slider turns A kinematic once it reaches limitMin.
 * reattach: which ends move to the nearest piece when their body breaks, even after the constraint was released.
 */
struct ConstraintComponent
{
    static constexpr const char* COMPONENT_NAME = "ConstraintComponent";

    Physics::ConstraintType type{Physics::ConstraintType::Point};
    EntityRef bodyA;
    EntityRef bodyB;
    bool bLimits{false};
    float limitMin{0.0f};
    float limitMax{0.0f};
    bool bFreezeAtMin{false};
    float motorFrequency{0.0f};
    float motorDamping{1.0f};
    float motorTarget{0.0f};
    glm::vec3 pulleyFixedA{-1.0f, 0.0f, 0.0f};
    glm::vec3 pulleyFixedB{1.0f, 0.0f, 0.0f};
    glm::vec3 pulleyBodyPointA{0.0f};
    glm::vec3 pulleyBodyPointB{0.0f};
    float pulleyRatio{1.0f};
    float pulleyMinLength{0.0f};
    float pulleyMaxLength{-1.0f};
    glm::vec3 distanceEnd{0.0f, -1.0f, 0.0f};
    float distanceMin{0.0f};
    float distanceMax{-1.0f};
    ConstraintReattach reattach{ConstraintReattach::Both};

    WILL_REFLECT(ConstraintComponent,
        WILL_FIELD(type, .enumNames = "Fixed\0Point\0Hinge\0Slider\0Pulley\0Distance\0"),
        WILL_FIELD(bodyA),
        WILL_FIELD(bodyB),
        WILL_FIELD(bLimits, .key = "limits", WILL_SHOW_IF(self.type == Physics::ConstraintType::Hinge || self.type == Physics::ConstraintType::Slider)),
        WILL_FIELD(limitMin, .speed = 0.05f, WILL_SHOW_IF(self.bLimits && (self.type == Physics::ConstraintType::Hinge || self.type == Physics::ConstraintType::Slider))),
        WILL_FIELD(limitMax, .speed = 0.05f, WILL_SHOW_IF(self.bLimits && (self.type == Physics::ConstraintType::Hinge || self.type == Physics::ConstraintType::Slider))),
        WILL_FIELD(bFreezeAtMin, .key = "freezeAtMin", WILL_SHOW_IF(self.bLimits && self.type == Physics::ConstraintType::Slider)),
        WILL_FIELD(motorFrequency, .min = 0.0f, .speed = 0.05f, WILL_SHOW_IF(self.type == Physics::ConstraintType::Hinge || self.type == Physics::ConstraintType::Slider)),
        WILL_FIELD(motorDamping, .min = 0.0f, .speed = 0.05f, WILL_SHOW_IF(self.motorFrequency > 0.0f && (self.type == Physics::ConstraintType::Hinge || self.type == Physics::ConstraintType::Slider))),
        WILL_FIELD(motorTarget, .speed = 0.05f, WILL_SHOW_IF(self.motorFrequency > 0.0f && (self.type == Physics::ConstraintType::Hinge || self.type == Physics::ConstraintType::Slider))),
        WILL_FIELD(pulleyFixedA, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(pulleyFixedB, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(pulleyBodyPointA, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(pulleyBodyPointB, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(pulleyRatio, .min = 0.01f, .speed = 0.05f, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(pulleyMinLength, .speed = 0.05f, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(pulleyMaxLength, .speed = 0.05f, WILL_SHOW_IF(self.type == Physics::ConstraintType::Pulley)),
        WILL_FIELD(distanceEnd, WILL_SHOW_IF(self.type == Physics::ConstraintType::Distance)),
        WILL_FIELD(distanceMin, .min = 0.0f, .speed = 0.05f, WILL_SHOW_IF(self.type == Physics::ConstraintType::Distance)),
        WILL_FIELD(distanceMax, .speed = 0.05f, WILL_SHOW_IF(self.type == Physics::ConstraintType::Distance)),
        WILL_FIELD(reattach, .key = "reattachOnBreak", .enumNames = "None\0Both\0End A\0End B\0"))

    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};

struct ConstraintReleaseRequest
{
    static constexpr const char* COMPONENT_NAME = "ConstraintReleaseRequest";
};

struct ConstraintRuntime
{
    static constexpr const char* COMPONENT_NAME = "ConstraintRuntime";

    Physics::ConstraintHandle handle{Physics::ConstraintHandle::INVALID};
    /** The current ends: the authored refs, or the shards a break moved them to. An end that is gone stays here and resolves to nothing. */
    EntityRef endA;
    EntityRef endB;
    entt::entity entityA{entt::null};
    entt::entity entityB{entt::null};
    Physics::BodyHandle bodyA;
    Physics::BodyHandle bodyB;
    glm::vec3 pointA{0.0f};
    glm::quat rotationA{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 pointB{0.0f};
    glm::quat rotationB{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 pulleyFixedA{0.0f};
    glm::vec3 pulleyFixedB{0.0f};
    float distanceMax{-1.0f};
    bool bResolved{false};
    bool bHasFrame{false};
    bool bReleased{false};

    WILL_REFLECT(ConstraintRuntime,
        WILL_FIELD(endA),
        WILL_FIELD(endB),
        WILL_FIELD(pointA),
        WILL_FIELD(rotationA),
        WILL_FIELD(pointB),
        WILL_FIELD(rotationB),
        WILL_FIELD(pulleyFixedA),
        WILL_FIELD(pulleyFixedB),
        WILL_FIELD(distanceMax),
        WILL_FIELD(bHasFrame),
        WILL_FIELD(bReleased))

    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
};

/** A constraint end that existed and no longer does: destroyed while running, or not found when a runtime scene is restored. */
bool IsEndGone(const Engine::SystemRegistry& registry, const EntityRef& end, entt::entity entity);
}

#endif //WILL_ENGINE_CONSTRAINT_COMPONENT_H
