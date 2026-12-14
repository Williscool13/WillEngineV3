//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_BALLANCE_POWER_COMPONENT_H
#define WILL_ENGINE_BALLANCE_POWER_COMPONENT_H

#include "engine/component_registry.h"
#include "engine/core/entity_ref.h"
#include "core/containers/inline_string.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
struct PowerGroupComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PowerGroupComponent";

    bool bPoweredAtStart{true};

    WILL_REFLECT(PowerGroupComponent, WILL_FIELD(bPoweredAtStart, .key = "poweredAtStart"))
};

struct PowerGroupRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PowerGroupRuntime";

    bool bPowered{true};

    WILL_REFLECT(PowerGroupRuntime, WILL_FIELD(bPowered))
};

/** Powering one child group powers off its sibling groups. */
struct PowerRadioTag
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "PowerRadioTag";
};

/** Unset group: the nearest group above. */
struct IndicatorComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "IndicatorComponent";

    Engine::EntityRef group;

    WILL_REFLECT(IndicatorComponent, WILL_FIELD(group))
};

/** Quake light style: each letter is one step, 'a' dark, 'm' authored intensity, 'z' double. Plays from the start each time the light switches on; unlooped holds the last letter. */
struct LightStyleComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "LightStyleComponent";

    Core::InlineString<64> pattern;
    float stepsPerSecond{10.0f};
    bool bLoop{true};

    WILL_REFLECT(LightStyleComponent,
        WILL_FIELD(pattern),
        WILL_FIELD(stepsPerSecond, .min = 0.1f, .speed = 0.1f),
        WILL_FIELD(bLoop, .key = "loop"))
};

struct LightStyleRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "LightStyleRuntime";

    float time{0.0f};

    WILL_REFLECT(LightStyleRuntime, WILL_FIELD(time))
};
}

#endif //WILL_ENGINE_BALLANCE_POWER_COMPONENT_H
