//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_ROPE_COMPONENT_H
#define WILL_ENGINE_ROPE_COMPONENT_H

#include <cstdint>
#include <entt/entt.hpp>

#include "assets/asset_manager_types.h"
#include "assets/ids/material_id.h"
#include "assets/ids/model_id.h"
#include "core/containers/inline_vector.h"
#include "core/memory/range_allocator.h"
#include "core/types/math.h"
#include "core/reflection/reflection.h"
#include "engine/component_registry.h"
#include "engine/core/entity_ref.h"
#include "physics/body_handle.h"
#include "physics/constraint_handle.h"
#include "physics/physics_layers.h"
#include "physics/physics_world.h"

namespace Engine::Component
{
struct RopeComponent
{
    static constexpr const char* COMPONENT_NAME = "RopeComponent";
    static constexpr uint32_t MAX_LINKS = 64;
    static constexpr uint32_t MAX_INITIAL_PATH = 8;

    Assets::MaterialID material{};
    float radius{0.05f};
    int32_t sides{16};
    int32_t ringsPerLink{8};
    float segmentLength{0.5f};
    float mass{1.0f};
    float damping{0.1f};
    float bendRadius{0.25f};
    float cutAt{0.5f};
    uint16_t layer{Physics::Layers::MOVING};
    bool bFreeEnd{false};
    bool bJoinEnds{false};
    glm::vec3 exitA{0.0f};
    glm::vec3 exitB{0.0f};
    /** While this constraint holds, every link is welded to bodyA. */
    EntityRef hold;
    Core::InlineVector<glm::vec3, MAX_INITIAL_PATH> initialPath;

    WILL_REFLECT(RopeComponent,
        WILL_FIELD(material),
        WILL_FIELD(radius, .min = 0.001f, .speed = 0.005f),
        WILL_FIELD(sides, .min = 4, .max = 16),
        WILL_FIELD(ringsPerLink, .min = 2, .max = 8),
        WILL_FIELD(segmentLength, .min = 0.05f, .speed = 0.01f),
        WILL_FIELD(mass, .min = 0.01f, .speed = 0.05f),
        WILL_FIELD(damping, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(bendRadius, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(cutAt, .min = 0.0f, .max = 1.0f, .speed = 0.01f),
        WILL_FIELD(layer),
        WILL_FIELD(bFreeEnd),
        WILL_FIELD(bJoinEnds),
        WILL_FIELD(exitA, WILL_SHOW_IF(!self.bJoinEnds)),
        WILL_FIELD(exitB, WILL_SHOW_IF(!self.bFreeEnd && !self.bJoinEnds)),
        WILL_FIELD(hold),
        WILL_FIELD(initialPath, WILL_SHOW_IF(false)))

    static ComponentEditorResult DrawEditor(EngineContext* ctx, EngineState* state, SystemRegistry& registry, EditContext& edit, const char* name);
};

struct RopeEndFollowComponent
{
    static constexpr const char* COMPONENT_NAME = "RopeEndFollowComponent";
    static constexpr bool MOVES_ENTITY = true;

    EntityRef rope;
    bool bEndB{false};

    WILL_REFLECT(RopeEndFollowComponent,
        WILL_FIELD(rope),
        WILL_FIELD(bEndB))
};

/** One wheel of a pulley rope: the block sits on the wheel centre with its axle on local Z and turns to the rope's plane; a sheave spins about its local Z. */
struct PulleyWheelComponent
{
    static constexpr const char* COMPONENT_NAME = "PulleyWheelComponent";
    static constexpr bool MOVES_ENTITY = true;

    EntityRef rope;
    bool bWheelB{false};
    bool bSheave{false};

    WILL_REFLECT(PulleyWheelComponent,
        WILL_FIELD(rope),
        WILL_FIELD(bWheelB),
        WILL_FIELD(bSheave))
};

struct RopeRuntime
{
    static constexpr const char* COMPONENT_NAME = "RopeRuntime";

    Core::InlineVector<Physics::BodyHandle, RopeComponent::MAX_LINKS> links;
    Core::InlineVector<Physics::ConstraintHandle, RopeComponent::MAX_LINKS + 1> joints;
    Core::InlineVector<Physics::ConstraintHandle, RopeComponent::MAX_LINKS> welds;
    Core::InlineVector<float, RopeComponent::MAX_LINKS> linkLengths;
    Physics::BodyHandle pinnedA;
    Physics::BodyHandle pinnedB;
    Physics::ConstraintHandle tether;
    float tetherLength{0.0f};
    /** Pinned body's centre-of-mass frame; world space when pinned to the world. */
    Vec3 pinPointA{0.0f};
    Vec3 pinPointB{0.0f};
    bool bPinA{false};
    bool bPinB{false};
    bool bClampA{false};
    bool bClampB{false};
    bool bLoop{false};
    Assets::StaticModelHandle templates[3]{};
    Assets::StaticModelHandle pendingTemplate{};
    uint32_t deformSlots[3]{~0u, ~0u, ~0u};
    Core::RangeAllocator::Range instances[3]{};
    Core::RangeAllocator::Range modelRange{};
    Vec3 lastA{0.0f};
    Vec3 lastB{0.0f};
    float lastLength{-1.0f};
    float lastRadius{-1.0f};
    Core::InlineVector<Vec3, RopeComponent::MAX_INITIAL_PATH> lastInitialPath;
    uint64_t cutJoints{0};
    bool bChainFailed{false};
    bool bHoldReleased{false};
    bool bMoved{false};

    /** Pulley ropes: the fixed points last laid, the length held while running, each wheel's pose and spin, and each end's frame with +Y into the rope. */
    Vec3 lastFixedA{0.0f};
    Vec3 lastFixedB{0.0f};
    float pulleyLength{-1.0f};
    bool bPulleyRunning{false};
    bool bWheels{false};
    Vec3 wheelCentre[2]{};
    Quat wheelFrame[2]{Quat{1.0f, 0.0f, 0.0f, 0.0f}, Quat{1.0f, 0.0f, 0.0f, 0.0f}};
    float wheelTravel[2]{};
    float wheelRestTravel[2]{};
    float wheelRadius[2]{};
    Quat pulleyEnd[2]{Quat{1.0f, 0.0f, 0.0f, 0.0f}, Quat{1.0f, 0.0f, 0.0f, 0.0f}};
    bool bPulleyEnds{false};
    bool bDangle[2]{};
    Vec3 dangleEnd[2]{};
    Vec3 dangleVelocity[2]{};
    float dangleLength[2]{};
    float dangleRope[2]{};
    static constexpr uint32_t SPAN_POINTS = 25;
    bool bSpan{false};
    Vec3 spanPoints[SPAN_POINTS]{};
    Vec3 spanPrevious[SPAN_POINTS]{};

    static void SerializeRuntime(const Engine::EngineContext* ctx, const Engine::EngineState* state, const Engine::SystemRegistry& registry, entt::entity entity, Core::TextWriter& w);
    static void DeserializeRuntime(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity, const Core::TextReader& r);
    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
};

struct RopeSpanRuntime
{
    static constexpr const char* COMPONENT_NAME = "RopeSpanRuntime";

    Vec3 a{0.0f};
    Vec3 b{0.0f};
    float length{0.0f};
};

/** Saved link poses, set by a runtime scene load and consumed when the chain is built. */
struct RopePoseRequest
{
    static constexpr const char* COMPONENT_NAME = "RopePoseRequest";

    Core::InlineVector<Physics::BodyPose, RopeComponent::MAX_LINKS> links;
    uint64_t cutJoints{0};
};
}

#endif //WILL_ENGINE_ROPE_COMPONENT_H
