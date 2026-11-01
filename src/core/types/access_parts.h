#ifndef WILL_ENGINE_ACCESS_PARTS_H
#define WILL_ENGINE_ACCESS_PARTS_H

namespace Core
{
/** A type's `using ACCESS_PARTS = AccessParts<...>`: accessing it is accessing all of these. Declare a part instead to overlap with systems touching the others. */
template<typename... T>
struct AccessParts
{};
} // Core

#endif //WILL_ENGINE_ACCESS_PARTS_H
