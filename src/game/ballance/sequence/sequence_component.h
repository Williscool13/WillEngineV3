//
// Created by William on 2026-11-07.
//

#ifndef WILL_ENGINE_BALLANCE_SEQUENCE_COMPONENT_H
#define WILL_ENGINE_BALLANCE_SEQUENCE_COMPONENT_H

#include <cstdint>

#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "core/types/math.h"
#include "engine/component_registry.h"
#include "engine/core/entity_ref.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
enum class SequenceAction : uint32_t
{
    TimeScale = 0,
    Break = 1,
    Move = 2,
    Rotate = 3,
    Checkpoint = 4,
    Play = 5,
    Power = 6,
    Release = 7,
    Aim = 8,
    Flag = 9,
};

/** Move and Rotate pacing. In accelerates into a dead stop; Out leaves at full speed and settles. */
enum class SequenceEase : uint32_t
{
    Smooth = 0,
    In = 1,
    Out = 2,
    Linear = 3,
};

/**
 * Plays its children's events from 0 when the ball enters the trigger box (zero for none), on a Play event or on `b.seq <name>`.
 * minPressSpeed is along -Y. `watch` plays it once nothing under it is breakable, or once `watchBreaks` of its breakables have broken.
 * watchFlag plays it once that progress flag is set; -1 for none.
 */
struct SequenceComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SequenceComponent";

    Vec3 triggerHalfExtents{0.0f};
    bool bOnce{true};
    float minPressSpeed{0.0f};
    Engine::EntityRef watch;
    uint32_t watchBreaks{0};
    int32_t watchFlag{-1};

    WILL_REFLECT(SequenceComponent,
        WILL_FIELD(triggerHalfExtents, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(bOnce),
        WILL_FIELD(minPressSpeed, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(watch),
        WILL_FIELD(watchBreaks, .min = 0.0f, WILL_SHOW_IF(self.watch.stableId.IsValid())),
        WILL_FIELD(watchFlag, .min = -1.0f, .max = 63.0f))
};

struct SequenceRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SequenceRuntime";

    bool bPlaying{false};
    bool bPlayed{false};
    float time{0.0f};
    uint32_t watchPeak{0};

    WILL_REFLECT(SequenceRuntime, WILL_FIELD(bPlaying), WILL_FIELD(bPlayed), WILL_FIELD(time), WILL_FIELD(watchPeak))
};

struct SequencePlayRequest
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SequencePlayRequest";
};

/**
 * TimeScale, Break and Release act on everything under `target`, the whole scene when unset.
 * Release launches each freed Fixed constraint's bodyA at `offset` in bodyB's frame, plus up to `value` m/s and rad/s of random velocity and spin.
 * Rotate's offset is axis-angle degrees in the target's frame; Power: value 1 on, 0 off.
 * Aim: the target cannon rests and fires at `value` degrees of tilt from then on, turning there at its own tiltSpeed.
 * Flag: sets progress flag `flag`; flags are only ever set.
 */
struct SequenceEventComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SequenceEventComponent";

    float time{0.0f};
    SequenceAction action{SequenceAction::TimeScale};
    Engine::EntityRef target;
    float value{0.0f};
    float duration{0.0f};
    SequenceEase ease{SequenceEase::Smooth};
    Vec3 offset{0.0f};
    uint32_t flag{0};

    WILL_REFLECT(SequenceEventComponent,
        WILL_FIELD(time, .min = 0.0f, .speed = 0.05f),
        WILL_FIELD(action, .enumNames = "TimeScale\0Break\0Move\0Rotate\0Checkpoint\0Play\0Power\0Release\0Aim\0Flag\0"),
        WILL_FIELD(target),
        WILL_FIELD(value, .min = 0.0f, .speed = 0.01f, WILL_SHOW_IF(self.action == SequenceAction::TimeScale || self.action == SequenceAction::Power || self.action == SequenceAction::Aim || self.action == SequenceAction::Release)),
        WILL_FIELD(duration, .min = 0.0f, .speed = 0.05f, WILL_SHOW_IF(self.action == SequenceAction::TimeScale || self.action == SequenceAction::Move || self.action == SequenceAction::Rotate)),
        WILL_FIELD(ease, .enumNames = "Smooth\0In\0Out\0Linear\0", WILL_SHOW_IF(self.action == SequenceAction::Move || self.action == SequenceAction::Rotate)),
        WILL_FIELD(offset, .speed = 0.05f, WILL_SHOW_IF(self.action == SequenceAction::Move || self.action == SequenceAction::Rotate || self.action == SequenceAction::Release)),
        WILL_FIELD(flag, .max = 63.0f, WILL_SHOW_IF(self.action == SequenceAction::Flag)))
};

/** The game's progress flags, one per level: Flag events set them and sequences' watchFlag waits on them. flagNames labels each flag by index. */
struct ProgressComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ProgressComponent";
    static constexpr uint32_t MAX_FLAGS = 64;

    Core::InlineVector<Core::InlineString<48>, MAX_FLAGS> flagNames;

    WILL_REFLECT(ProgressComponent, WILL_FIELD(flagNames))
};

struct ProgressRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ProgressRuntime";

    uint64_t flags{0};

    WILL_REFLECT(ProgressRuntime, WILL_FIELD(flags))
};

struct SequenceEventRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "SequenceEventRuntime";

    bool bDone{false};
    float applied{0.0f};
    float from{1.0f};

    WILL_REFLECT(SequenceEventRuntime, WILL_FIELD(bDone), WILL_FIELD(applied), WILL_FIELD(from))
};
}

#endif //WILL_ENGINE_BALLANCE_SEQUENCE_COMPONENT_H
