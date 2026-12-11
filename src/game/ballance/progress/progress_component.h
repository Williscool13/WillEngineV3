//
// Created by William on 2026-12-11.
//

#ifndef WILL_ENGINE_BALLANCE_PROGRESS_COMPONENT_H
#define WILL_ENGINE_BALLANCE_PROGRESS_COMPONENT_H

#include <cstdint>

#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "engine/component_registry.h"
#include "core/reflection/reflection.h"
#include "game/ballance/fwd_components.h"

namespace Ballance::Component
{
/** bStartSet flags are set when Play starts, in editor builds only. */
struct ProgressFlag
{
    Core::InlineString<48> name;
    bool bStartSet{false};

    WILL_REFLECT(ProgressFlag, WILL_FIELD(name), WILL_FIELD(bStartSet))
};

/** The game's progress flags, one per level, labelled by index. Flags are only ever set. */
struct ProgressComponent
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ProgressComponent";
    static constexpr uint32_t MAX_FLAGS = 64;

    Core::InlineVector<ProgressFlag, MAX_FLAGS> flags;

    WILL_REFLECT(ProgressComponent, WILL_FIELD(flags))
};

struct ProgressRuntime
{
    static constexpr const char* COMPONENT_DOMAIN = BALLANCE_DOMAIN;
    static constexpr const char* COMPONENT_NAME = "ProgressRuntime";

    uint64_t flags{0};

    WILL_REFLECT(ProgressRuntime, WILL_FIELD(flags))
};
}

#endif //WILL_ENGINE_BALLANCE_PROGRESS_COMPONENT_H
