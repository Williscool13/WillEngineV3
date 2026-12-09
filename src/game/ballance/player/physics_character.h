//
// Created by William on 2026-03-21.
//

#ifndef WILL_ENGINE_PHYSICS_CHARACTER_H
#define WILL_ENGINE_PHYSICS_CHARACTER_H

#include <cstdint>

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include "core/string_id.h"
#include "physics/constraint_handle.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;
}

namespace Physics
{
class PhysicsWorld;
}

namespace Ballance
{
struct GrappleState
{
    bool bUnlocked{false};
    entt::entity point{entt::null};
    entt::entity target{entt::null};
    Physics::ConstraintHandle constraint{Physics::ConstraintHandle::INVALID};
    float length{0.0f};
    bool bPressQueued{false};
    bool bWasHooked{false};
};

class PhysicsCharacter
{
public:
    void Initialize(Engine::EngineState* gameState, Engine::EngineContext* ctx, glm::vec3 spawnPosition, Engine::SystemRegistry& registry);
    void Update(float deltaTime, const glm::vec3& moveInput, bool jumpRequested, const Physics::PhysicsWorld* physicsWorld, Engine::SystemRegistry& registry);
    void Shutdown(const Physics::PhysicsWorld* physicsWorld, Engine::SystemRegistry& registry);

    [[nodiscard]] entt::entity GetEntity() const { return entity; }
    [[nodiscard]] glm::vec3 GetPosition(Engine::SystemRegistry& registry) const;
    [[nodiscard]] glm::vec3 GetInterpolatedPosition(Engine::SystemRegistry& registry) const;
    [[nodiscard]] glm::vec3 GetLinearVelocity(Engine::SystemRegistry& registry) const;
    [[nodiscard]] bool IsGrounded() const;
    [[nodiscard]] float GetRadius() const { return sphereRadius; }
    void SetAirJumps(uint32_t count)
    {
        airJumpsUnlocked = count;
        airJumpsLeft = count;
    }
    [[nodiscard]] uint32_t GetAirJumps() const { return airJumpsUnlocked; }
    [[nodiscard]] GrappleState& GetGrapple() { return grapple; }

private:
    bool CheckGrounded(const Physics::PhysicsWorld* physicsWorld, Engine::SystemRegistry& registry) const;
    bool CheckContactSupport(Engine::SystemRegistry& registry) const;

    Engine::EngineState* engineState{nullptr};
    const Physics::PhysicsWorld* physicsWorld{nullptr};
    entt::entity entity{entt::null};

    float sphereRadius{0.5f};

    bool grounded{false};
    bool contactSupport{false};
    uint64_t lastStepCount{0};
    float coyoteTimer{0.0f};
    float jumpBufferTimer{0.0f};
    float jumpLockout{0.0f};
    uint32_t airJumpsUnlocked{0};
    uint32_t airJumpsLeft{0};
    GrappleState grapple;
};
} // Ballance

#endif //WILL_ENGINE_PHYSICS_CHARACTER_H
