//
// Created by William on 2026-03-08.
//

#ifndef WILL_ENGINE_RENDER_MATERIAL_ID_H
#define WILL_ENGINE_RENDER_MATERIAL_ID_H

#include <cstdint>

#include "core/containers/hash.h"

namespace Render
{
struct MaterialID
{
    uint64_t id = 0;

    constexpr MaterialID() = default;
    constexpr explicit MaterialID(uint64_t id) : id(id) {}

    constexpr explicit operator bool() const { return id != 0; }
    constexpr bool operator==(MaterialID other) const { return id == other.id; }
    constexpr bool operator!=(MaterialID other) const { return id != other.id; }
    constexpr bool operator<(MaterialID other)  const { return id < other.id;  }

    [[nodiscard]] constexpr bool IsValid() const { return id != 0; }

    static const MaterialID INVALID;
};

inline const MaterialID MaterialID::INVALID{};
} // Render

namespace Core
{
template<> struct Hash<Render::MaterialID> { uint64_t operator()(Render::MaterialID m) const { return m.id; } };
}

#endif //WILL_ENGINE_RENDER_MATERIAL_ID_H
