//
// Created by William on 2026-11-19.
//

#ifndef WILL_ENGINE_SKINNED_MODEL_ID_H
#define WILL_ENGINE_SKINNED_MODEL_ID_H

#include <cstdint>

#include "core/containers/hash.h"

namespace Assets
{
struct SkinnedModelID
{
    uint64_t id = 0;

    constexpr SkinnedModelID() = default;
    constexpr explicit SkinnedModelID(uint64_t id) : id(id) {}

    constexpr explicit operator bool() const { return id != 0; }
    constexpr bool operator==(SkinnedModelID other) const { return id == other.id; }
    constexpr bool operator!=(SkinnedModelID other) const { return id != other.id; }
    constexpr bool operator<(SkinnedModelID other) const { return id < other.id; }

    [[nodiscard]] constexpr bool IsValid() const { return id != 0; }

    static const SkinnedModelID INVALID;
};

inline const SkinnedModelID SkinnedModelID::INVALID{};
} // Assets

namespace Core
{
template<> struct Hash<Assets::SkinnedModelID> { uint64_t operator()(Assets::SkinnedModelID m) const { return m.id; } };
}

#endif //WILL_ENGINE_SKINNED_MODEL_ID_H
