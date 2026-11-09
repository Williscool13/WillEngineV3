//
// Created by William on 2026-11-09.
//

#ifndef WILL_ENGINE_CONSTRAINT_HANDLE_H
#define WILL_ENGINE_CONSTRAINT_HANDLE_H

#include "core/memory/handle.h"

namespace Physics
{
struct ConstraintSlot;

using ConstraintHandle = Core::Handle<ConstraintSlot>;
} // Physics

#endif //WILL_ENGINE_CONSTRAINT_HANDLE_H
