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
#include "physics/body_handle.h"
#include "physics/constraint_handle.h"
#include "physics/physics_layers.h"

namespace Engine::Component
{
struct RopeComponent
{
    static constexpr const char* COMPONENT_NAME = "RopeComponent";
    static constexpr uint32_t MAX_LINKS = 64;
    static constexpr uint32_t MAX_PIECES = 256;

    Assets::ModelID segmentModel{};
    Assets::MaterialID material{};
    float radius{0.05f};
    int32_t sides{16};
    int32_t ringsPerLink{8};
    float segmentLength{0.5f};
    float mass{1.0f};
    float bendRadius{0.25f};
    float cutAt{0.5f};
    uint16_t layer{Physics::Layers::MOVING};

    WILL_REFLECT(RopeComponent,
        WILL_FIELD(segmentModel),
        WILL_FIELD(material),
        WILL_FIELD(radius, .min = 0.001f, .speed = 0.005f),
        WILL_FIELD(sides, .min = 4, .max = 16),
        WILL_FIELD(ringsPerLink, .min = 2, .max = 8),
        WILL_FIELD(segmentLength, .min = 0.05f, .speed = 0.01f),
        WILL_FIELD(mass, .min = 0.01f, .speed = 0.05f),
        WILL_FIELD(bendRadius, .min = 0.0f, .speed = 0.01f),
        WILL_FIELD(cutAt, .min = 0.0f, .max = 1.0f, .speed = 0.01f),
        WILL_FIELD(layer))
};

struct RopeRuntime
{
    static constexpr const char* COMPONENT_NAME = "RopeRuntime";

    Core::InlineVector<entt::entity, RopeComponent::MAX_PIECES> segments;
    Core::InlineVector<Physics::BodyHandle, RopeComponent::MAX_LINKS> links;
    Core::InlineVector<Physics::ConstraintHandle, RopeComponent::MAX_LINKS + 1> joints;
    Core::InlineVector<float, RopeComponent::MAX_LINKS> linkLengths;
    Physics::BodyHandle pinnedA;
    Physics::BodyHandle pinnedB;
    Assets::StaticModelHandle templates[3]{};
    uint32_t deformSlots[3]{~0u, ~0u, ~0u};
    Core::RangeAllocator::Range instances[3]{};
    Core::RangeAllocator::Range modelRange{};
    Vec3 lastA{0.0f};
    Vec3 lastB{0.0f};
    float lastLength{-1.0f};
    bool bCut{false};
    bool bChainFailed{false};

    static void OnDestroy(Engine::EngineContext* ctx, Engine::EngineState* state, Engine::SystemRegistry& registry, entt::entity entity);
};
}

#endif //WILL_ENGINE_ROPE_COMPONENT_H
