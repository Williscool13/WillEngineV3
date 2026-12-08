//
// Created by William on 2026-11-06.
//

#ifndef WILL_ENGINE_BALLANCE_BALL_CONTROL_COMPONENT_H
#define WILL_ENGINE_BALLANCE_BALL_CONTROL_COMPONENT_H

#include "engine/component_registry.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
/**
 * On the player ball; speeds and accelerations are in m/s and m/s^2, so they hold whatever the ball's size and mass. Input torque rolls it at `rollAcceleration`,
 * fading out from `capStart` of `maxRollSpeed` along the input and multiplied by `counterSteer` against its spin.
 * Airborne, input across its horizontal velocity steers, input against it brakes, and input along it pushes only as far as its spin already rolls that way.
 * Jump still works `coyoteTime` after leaving the ground unless launched upward, and a press up to `jumpBuffer` before landing jumps on landing.
 * A ground jump never stacks on a launch: while rising faster than `jumpSpeed` only an air jump fires, adding `jumpSpeed` to the climb.
 * An air jump turns the horizontal velocity and spin about the vertical towards the input, `airJumpRedirect` of the way, keeping speed.
 * Airborne, spin eases towards rolling along the velocity at `airSpinMatch` (1/s).
 */
struct BallControlComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "BallControlComponent";

    float rollAcceleration{6.2f};
    float maxRollSpeed{10.0f};
    float capStart{0.8f};
    float counterSteer{2.5f};
    float airSteer{6.0f};
    float airBrake{9.0f};
    float airPush{3.0f};
    float airFullSpinSpeed{6.0f};
    float airSpinMatch{4.0f};
    float jumpSpeed{4.35f};
    float coyoteTime{0.1f};
    float jumpBuffer{0.12f};
    float airJumpRedirect{1.0f};

    WILL_REFLECT(BallControlComponent,
        WILL_FIELD(rollAcceleration, .category = "Rolling", .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(maxRollSpeed, .min = 0.1f, .speed = 0.1f),
        WILL_FIELD(capStart, .min = 0.0f, .max = 1.0f, .speed = 0.01f),
        WILL_FIELD(counterSteer, .min = 1.0f, .speed = 0.05f),
        WILL_FIELD(airSteer, .category = "Air Control", .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(airBrake, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(airPush, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(airFullSpinSpeed, .min = 0.1f, .speed = 0.05f),
        WILL_FIELD(airSpinMatch, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(jumpSpeed, .category = "Jump", .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(coyoteTime, .min = 0.0f, .speed = 0.005f),
        WILL_FIELD(jumpBuffer, .min = 0.0f, .speed = 0.005f),
        WILL_FIELD(airJumpRedirect, .min = 0.0f, .max = 1.0f, .speed = 0.01f))
};
} // Ballance::Component

#endif //WILL_ENGINE_BALLANCE_BALL_CONTROL_COMPONENT_H
