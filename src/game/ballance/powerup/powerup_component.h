//
// Created by William on 2026-12-06.
//

#ifndef WILL_ENGINE_BALLANCE_POWERUP_COMPONENT_H
#define WILL_ENGINE_BALLANCE_POWERUP_COMPONENT_H

#include <cstdint>

#include "engine/component_registry.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
enum class PowerupType : uint32_t
{
    AirJump = 0,
    Grapple = 1,
};

/**
 * On a sensor body. The ball touching it gains the powerup until Play stops, and the pickup and its children are destroyed.
 * Taking it sets progress flag `flag`, and the flag being set takes it wherever it is; -1 for none.
 */
struct PowerupComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PowerupComponent";

    PowerupType type{PowerupType::AirJump};
    uint32_t count{1};
    int32_t flag{-1};

    WILL_REFLECT(PowerupComponent,
        WILL_FIELD(type, .enumNames = "AirJump\0Grapple\0"),
        WILL_FIELD(count, .min = 1.0f),
        WILL_FIELD(flag, .min = -1.0f, .max = 63.0f))
};
}

#endif //WILL_ENGINE_BALLANCE_POWERUP_COMPONENT_H
