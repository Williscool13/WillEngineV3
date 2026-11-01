//
// Created by William on 2026-07-04.
//

#ifndef WILL_ENGINE_INPUT_RESOLVE_H
#define WILL_ENGINE_INPUT_RESOLVE_H

#include "engine/input/input_frame.h"

namespace Engine
{
struct InputState;
enum class InputContext : uint8_t;

void ResolveInputActions(const Engine::InputFrame& frame, InputContext context, InputState& input);
} // Engine

#endif //WILL_ENGINE_INPUT_RESOLVE_H
