//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_BALLANCE_POWER_COMPONENT_H
#define WILL_ENGINE_BALLANCE_POWER_COMPONENT_H

#include "engine/component_registry.h"
#include "engine/core/entity_ref.h"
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
}

#endif //WILL_ENGINE_BALLANCE_POWER_COMPONENT_H
