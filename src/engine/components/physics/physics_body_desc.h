//
// Created by William on 2026-03-21.
//

#ifndef WILL_ENGINE_PHYSICS_BODY_DESC_H
#define WILL_ENGINE_PHYSICS_BODY_DESC_H

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/detail/type_quat.hpp>

#include "core/containers/inline_vector.h"
#include "assets/ids/model_id.h"
#include "assets/ids/font_id.h"
#include "assets/asset_manager_types.h"
#include "assets/resources/model/model_types.h"
#include "engine/component_registry.h"
#include "engine/components/component_types.h"


namespace Engine::Component
{
enum class PhysicsMotionType : uint8_t
{
    Static,
    Kinematic,
    Dynamic,
};

/** Same values as Jolt's EMotionQuality. */
enum class PhysicsMotionQuality : uint8_t
{
    Discrete,
    LinearCast,
};

inline constexpr uint16_t NO_LAYER_OVERRIDE = 0xFFFF;

/** Identity needed to re-derive a 3D-text collision mesh on load (mirrors the component's fields). Valid when fontId is set and text is non-empty. */
struct Text3DShapeSource
{
    Assets::FontID fontId{};
    Core::InlineString<256> text{};
    float depth{0.2f};
    float flatness{0.005f};
    float tracking{0.0f};
    float scale{1.0f};
    float wrapWidth{0.0f};
    float bendRadius{0.0f};
    bool bSmoothNormals{true};
    Assets::Text3DAlign align{Assets::Text3DAlign::Left};
    Assets::Text3DAnchor anchor{Assets::Text3DAnchor::Baseline};
    bool bPrecise{false};

    WILL_REFLECT(Text3DShapeSource, WILL_FIELD(fontId), WILL_FIELD(text), WILL_FIELD(depth), WILL_FIELD(flatness), WILL_FIELD(tracking), WILL_FIELD(scale),
                 WILL_FIELD(wrapWidth), WILL_FIELD(bendRadius), WILL_FIELD(bSmoothNormals, .key = "smoothNormals"), WILL_FIELD(align), WILL_FIELD(anchor),
                 WILL_FIELD(bPrecise, .key = "precise"))

    bool IsValid() const { return fontId.IsValid() && text.Size() > 0; }
};

struct BoxShape
{
    glm::vec3 halfExtents{0.5f};

    WILL_REFLECT(BoxShape, WILL_FIELD(halfExtents))
};

struct SphereShape
{
    float radius{0.5f};

    WILL_REFLECT(SphereShape, WILL_FIELD(radius))
};

struct CapsuleShape
{
    float radius{0.5f};
    float halfHeight{0.5f};

    WILL_REFLECT(CapsuleShape, WILL_FIELD(radius), WILL_FIELD(halfHeight))
};

/** Mutually exclusive sources: modelId has priority, then procedural, spline, text3D. */
struct ColliderShape
{
    Assets::ModelID meshSourceModelId{};
    bool bMeshPrecise{false};
    Assets::ProceduralParams proceduralParams{};
    Assets::ProceduralRepeat proceduralRepeat{};
    Assets::SplineParams splineParams{};
    Text3DShapeSource text3DSource{};
    bool bSplineHollow{false};
    uint32_t meshSourceNodeIndex{~0u};

    WILL_REFLECT(ColliderShape, WILL_FIELD(meshSourceModelId), WILL_FIELD(bMeshPrecise, .key = "meshPrecise"),
                 WILL_FIELD(proceduralParams, .key = "proceduralType"), WILL_FIELD(proceduralRepeat), WILL_FIELD(splineParams), WILL_FIELD(text3DSource),
                 WILL_FIELD(bSplineHollow, .key = "splineHollow"), WILL_FIELD(meshSourceNodeIndex, .key = "meshSourceNode"))

    [[nodiscard]] bool HasSource() const
    {
        return meshSourceModelId.IsValid() || !std::holds_alternative<std::monostate>(proceduralParams) || !splineParams.spline.points.IsEmpty() || text3DSource.IsValid();
    }
};

using PhysicsShapeGeometry = std::variant<BoxShape, SphereShape, CapsuleShape, ColliderShape>;

struct PhysicsShapeDesc
{
    PhysicsShapeGeometry geometry{};
    glm::vec3 offset{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 bakedScale{1.0f};

    WILL_REFLECT(PhysicsShapeDesc, WILL_FIELD(geometry, .key = "type"), WILL_FIELD(offset), WILL_FIELD(rotation), WILL_FIELD(bakedScale))
};

static constexpr int32_t MAX_BODY_SHAPES = 8;

struct PhysicsBodyDesc
{
    static constexpr const char* COMPONENT_NAME = "PhysicsBodyDesc";

    PhysicsMotionType motionType{PhysicsMotionType::Static};
    float mass{1.0f};
    /** Above zero, a moving body's mass is its shape's volume times this (kg/m^3) and `mass` is ignored. */
    float density{0.0f};
    float friction{0.5f};
    float restitution{0.0f};
    float linearDamping{0.05f};
    float angularDamping{0.05f};
    PhysicsMotionQuality motionQuality{PhysicsMotionQuality::Discrete};
    /** A Physics::Layers value, or NO_LAYER_OVERRIDE to pick from the motion type. */
    uint16_t layerOverride{NO_LAYER_OVERRIDE};
    bool bActive{true};
    bool bEnhancedInternalEdgeRemoval{false};
    bool bIsSensor{false};
    /** Freezes rotation about world X and Z so a moving body cannot tip; it can still turn about Y. */
    bool bLockTilt{false};

    Core::InlineVector<PhysicsShapeDesc, MAX_BODY_SHAPES> shapes;

    WILL_REFLECT(PhysicsBodyDesc,
        WILL_FIELD(motionType),
        WILL_FIELD(mass),
        WILL_FIELD(density, .min = 0.0f),
        WILL_FIELD(friction),
        WILL_FIELD(restitution),
        WILL_FIELD(linearDamping, .min = 0.0f),
        WILL_FIELD(angularDamping, .min = 0.0f),
        WILL_FIELD(motionQuality),
        WILL_FIELD(layerOverride),
        WILL_FIELD(bEnhancedInternalEdgeRemoval, .key = "enhancedInternalEdgeRemoval"),
        WILL_FIELD(bIsSensor, .key = "isSensor"),
        WILL_FIELD(bLockTilt, .key = "lockTilt"),
        WILL_FIELD(shapes))

    static void OnConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static void DeferredConstruct(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    /** Releases the runtime colliders and queues a DeferredConstruct. */
    static void RequestRebuild(Engine::SystemRegistry& registry, entt::entity entity);
    /** Removes the body and holds it off with a PhysicsSuspendedFlag; the desc stays. */
    static void Suspend(Engine::SystemRegistry& registry, entt::entity entity);
    /** Clears the suspension and rebuilds the body from the desc. */
    static void Resume(Engine::SystemRegistry& registry, entt::entity entity);
    static void OnEditCommit(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
    static Engine::ComponentEditorResult DrawEditor(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, Engine::EditContext& edit, const char* name);
};

/** A motion type set at runtime that wins over the desc's, e.g. a kinematic body let go to fall. Read through EffectiveMotionType. */
struct PhysicsMotionOverrideRuntime
{
    static constexpr const char* COMPONENT_NAME = "PhysicsMotionOverrideRuntime";

    PhysicsMotionType motionType{PhysicsMotionType::Dynamic};

    WILL_REFLECT(PhysicsMotionOverrideRuntime, WILL_FIELD(motionType))
};

struct PhysicsSuspendedFlag
{
    static constexpr const char* COMPONENT_NAME = "PhysicsSuspendedFlag";
};

inline PhysicsMotionType EffectiveMotionType(const Engine::SystemRegistry& registry, entt::entity entity, const PhysicsBodyDesc& desc)
{
    const auto* motionOverride = registry.TryGet<PhysicsMotionOverrideRuntime>(entity);
    return motionOverride ? motionOverride->motionType : desc.motionType;
}
}

#endif //WILL_ENGINE_PHYSICS_BODY_DESC_H
