//
// Created by William on 2026-03-12.
//

#ifndef WILL_ENGINE_MODEL_ID_H
#define WILL_ENGINE_MODEL_ID_H

#include <cstdint>

#include "core/containers/hash.h"

namespace Assets
{
struct ModelID
{
    uint64_t id = 0;

    constexpr ModelID() = default;
    constexpr explicit ModelID(uint64_t id) : id(id) {}

    constexpr explicit operator bool() const { return id != 0; }
    constexpr bool operator==(ModelID other) const { return id == other.id; }
    constexpr bool operator!=(ModelID other) const { return id != other.id; }
    constexpr bool operator<(ModelID other)  const { return id < other.id;  }

    [[nodiscard]] constexpr bool IsValid() const { return id != 0; }

    static const ModelID INVALID;
};

inline const ModelID ModelID::INVALID{};
} // Assets

namespace Core
{
template<> struct Hash<Assets::ModelID> { uint64_t operator()(Assets::ModelID m) const { return m.id; } };
}

#endif //WILL_ENGINE_MODEL_ID_H
