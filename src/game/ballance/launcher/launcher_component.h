//
// Created by William on 2026-11-05.
//

#ifndef WILL_ENGINE_BALLANCE_LAUNCHER_COMPONENT_H
#define WILL_ENGINE_BALLANCE_LAUNCHER_COMPONENT_H

#include <cstdint>

#include "core/types/math.h"

#include "engine/component_registry.h"
#include "engine/core/entity_ref.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
enum class PistonPhase : uint32_t
{
    Retracted = 0,
    Extending = 1,
    Holding = 2,
    Retracting = 3,
};

enum class PistonTrigger : uint32_t
{
    /** Once the ball has sat on the face for `chargeTime`. */
    Charge = 0,
    /** The moment the ball touches the face (or any side with `bTouchSides`), or its centre is over the face within its radius plus `touchReach`. */
    Touch = 1,
    /** Every `period` seconds, the first after `startDelay`. */
    Timer = 2,
};

/**
 * On a piston's root. When `trigger` says, the head, a kinematic child, shoots `stroke` metres along its own +Y, holds, and retracts; its face is its collider's +Y side.
 * The ball over the face while it extends, and any other dynamic body on the face as it fires, leaves along `launchDirection` (the head's frame)
 * at exactly `launchSpeed`, keeping `lateralKeep` of its velocity across it.
 */
struct PistonComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PistonComponent";
    static constexpr bool MOVES_ENTITY = true;

    Engine::EntityRef head;
    PistonTrigger trigger{PistonTrigger::Charge};
    float chargeTime{0.4f};
    bool bTouchSides{false};
    float touchReach{0.25f};
    float period{2.0f};
    float startDelay{0.0f};
    float stroke{1.0f};
    float extendSpeed{12.0f};
    float holdTime{0.25f};
    float retractSpeed{3.0f};
    float launchSpeed{14.0f};
    float lateralKeep{1.0f};
    Vec3 launchDirection{0.0f, 1.0f, 0.0f};

    WILL_REFLECT(PistonComponent,
        WILL_FIELD(head),
        WILL_FIELD(trigger, .enumNames = "Charge\0Touch\0Timer\0"),
        WILL_FIELD(chargeTime, .min = 0.0f, .speed = 0.05f, WILL_SHOW_IF(self.trigger == PistonTrigger::Charge)),
        WILL_FIELD(bTouchSides, WILL_SHOW_IF(self.trigger == PistonTrigger::Touch)),
        WILL_FIELD(touchReach, .min = 0.0f, .speed = 0.01f, WILL_SHOW_IF(self.trigger == PistonTrigger::Touch)),
        WILL_FIELD(period, .min = 0.05f, .speed = 0.05f, WILL_SHOW_IF(self.trigger == PistonTrigger::Timer)),
        WILL_FIELD(startDelay, .min = 0.0f, .speed = 0.05f, WILL_SHOW_IF(self.trigger == PistonTrigger::Timer)),
        WILL_FIELD(stroke, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(extendSpeed, .min = 0.01f, .speed = 0.1f),
        WILL_FIELD(holdTime, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(retractSpeed, .min = 0.01f, .speed = 0.1f),
        WILL_FIELD(launchSpeed, .min = 0.0f, .speed = 0.1f),
        WILL_FIELD(lateralKeep, .min = 0.0f, .max = 1.0f, .speed = 0.01f),
        WILL_FIELD(launchDirection))
};

struct PistonRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PistonRuntime";

    PistonPhase phase{PistonPhase::Retracted};
    float phaseTime{0.0f};
    /** Timer: seconds until the next shot. Charge: seconds the ball has sat on the face. */
    float timer{0.0f};
    /** Metres the head is out from its retracted position. */
    float extended{0.0f};
    bool bLaunched{false};

    WILL_REFLECT(PistonRuntime, WILL_FIELD(phase), WILL_FIELD(phaseTime), WILL_FIELD(timer), WILL_FIELD(extended), WILL_FIELD(bLaunched))
};

enum class CannonPhase : uint32_t
{
    Idle = 0,
    Tilting = 1,
    Aimed = 2,
    Fired = 3,
    Returning = 4,
};

/**
 * On a cannon's pitch pivot, which idles at its authored tilt (its +Y leaned towards its +X, 0 = along its parent's +Y) and whose chamber is a box of
 * `chamberHalfExtents` round it in its frame. Once the ball's centre is inside, the ball is held there while the pivot tilts to `tiltDegrees` at `tiltSpeed`
 * degrees a second; after `fireDelay` the ball leaves from `muzzle` along the muzzle's +Y at exactly `launchSpeed` with no spin, and `returnDelay` later
 * the pivot tilts back to its authored tilt. Mount it under a turret to aim it. A CannonAimRequest replaces both tilts for the rest of the run.
 */
struct CannonComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "CannonComponent";
    static constexpr bool MOVES_ENTITY = true;

    Engine::EntityRef muzzle;
    Vec3 chamberHalfExtents{0.7f, 0.6f, 0.7f};
    float tiltDegrees{35.0f};
    float tiltSpeed{70.0f};
    float fireDelay{0.3f};
    float launchSpeed{22.0f};
    float returnDelay{0.8f};

    WILL_REFLECT(CannonComponent,
        WILL_FIELD(muzzle),
        WILL_FIELD(chamberHalfExtents),
        WILL_FIELD(tiltDegrees, .min = 0.0f, .max = 90.0f, .speed = 0.5f),
        WILL_FIELD(tiltSpeed, .min = 1.0f, .speed = 1.0f),
        WILL_FIELD(fireDelay, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(launchSpeed, .min = 0.0f, .speed = 0.1f),
        WILL_FIELD(returnDelay, .min = 0.0f, .speed = 0.05f))
};

struct CannonRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "CannonRuntime";

    CannonPhase phase{CannonPhase::Idle};
    float phaseTime{0.0f};
    float tilt{0.0f};
    float restTilt{0.0f};
    bool bAimed{false};
    float aimTilt{0.0f};

    WILL_REFLECT(CannonRuntime, WILL_FIELD(phase), WILL_FIELD(phaseTime), WILL_FIELD(tilt), WILL_FIELD(restTilt), WILL_FIELD(bAimed), WILL_FIELD(aimTilt))
};

struct CannonAimRequest
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "CannonAimRequest";

    float tilt{0.0f};

    WILL_REFLECT(CannonAimRequest, WILL_FIELD(tilt))
};

/**
 * On a turret's root, which turns about its parent's +Y while the ball is inside any of its zones. A launcher mounted under it turns with it.
 * With `bLimitYaw` it stops at `minYawDegrees` and `maxYawDegrees` from its authored facing, counter-clockwise from above positive.
 */
struct TurretComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "TurretComponent";
    static constexpr bool MOVES_ENTITY = true;

    float yawSpeedDegrees{30.0f};
    bool bLimitYaw{false};
    float minYawDegrees{-45.0f};
    float maxYawDegrees{45.0f};

    WILL_REFLECT(TurretComponent,
        WILL_FIELD(yawSpeedDegrees, .speed = 0.5f),
        WILL_FIELD(bLimitYaw),
        WILL_FIELD(minYawDegrees, .min = -180.0f, .max = 0.0f, .speed = 0.5f),
        WILL_FIELD(maxYawDegrees, .min = 0.0f, .max = 180.0f, .speed = 0.5f))
};

/** How far a turret has turned from its authored facing, in degrees. */
struct TurretRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "TurretRuntime";

    float yawDegrees{0.0f};

    WILL_REFLECT(TurretRuntime, WILL_FIELD(yawDegrees))
};

/** A box of `halfExtents` round this entity, in its frame; while the ball's centre is inside, `turret` turns, counter-clockwise from above for `direction` 1 and clockwise for -1. */
struct TurretZoneComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "TurretZoneComponent";

    Engine::EntityRef turret;
    float direction{1.0f};
    Vec3 halfExtents{1.0f, 0.75f, 1.0f};

    WILL_REFLECT(TurretZoneComponent,
        WILL_FIELD(turret),
        WILL_FIELD(direction, .min = -1.0f, .max = 1.0f, .speed = 0.05f),
        WILL_FIELD(halfExtents))
};
}

#endif //WILL_ENGINE_BALLANCE_LAUNCHER_COMPONENT_H
