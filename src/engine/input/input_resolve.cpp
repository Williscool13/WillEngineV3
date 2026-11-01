//
// Created by William on 2026-07-04.
//

#include "input_resolve.h"

#include "engine/input/input_binding.h"

namespace Engine
{
void ResolveInputActions(const Engine::InputFrame& frame, InputContext context, InputState& input)
{
    input.mousePositionAbsolute = frame.mousePositionAbsolute;

    input.textInput.chars = frame.textInput;
    input.textInput.submit = frame.GetKey(Engine::Key::RETURN).pressed;
    input.textInput.backspace = frame.GetKey(Engine::Key::BACKSPACE).pressed;
    input.textInput.backspaceDown = frame.GetKey(Engine::Key::BACKSPACE).down;
    input.textInput.deleteForward = frame.GetKey(Engine::Key::DEL).pressed;
    input.textInput.deleteForwardDown = frame.GetKey(Engine::Key::DEL).down;
    input.textInput.left = frame.GetKey(Engine::Key::LEFT).pressed;
    input.textInput.leftDown = frame.GetKey(Engine::Key::LEFT).down;
    input.textInput.right = frame.GetKey(Engine::Key::RIGHT).pressed;
    input.textInput.rightDown = frame.GetKey(Engine::Key::RIGHT).down;
    input.textInput.home = frame.GetKey(Engine::Key::HOME).pressed;
    input.textInput.end = frame.GetKey(Engine::Key::END).pressed;
    input.textInput.up = frame.GetKey(Engine::Key::UP).pressed;
    input.textInput.down = frame.GetKey(Engine::Key::DOWN).pressed;

    if (input.bCaptureActive) { return; }

    for (Engine::ActionState& state : input.actionStates) {
        state.pressed = false;
        state.down = false;
        state.released = false;
        state.axis = {};
    }

    for (const ActionBinding& binding : input.bindings) {
        if (binding.context != context) { continue; }

        const size_t* idx = input.actionIndex.Find(binding.action);
        if (!idx) { continue; }
        Engine::ActionState& state = input.actionStates[*idx];

        const auto GetButtonState = [&frame](const BindingSource& src) -> const Engine::InputFrame::ButtonState& {
            switch (src.type) {
                case BindingSourceType::Key: return frame.GetKey(src.key);
                case BindingSourceType::MouseButton: return frame.GetMouse(src.mouseButton);
                case BindingSourceType::GamepadButton: return frame.GetGamepadButton(src.gamepadButton);
                default: return frame.GetKey(Engine::Key::UNKNOWN);
            }
        };

        if (binding.shape == BindingShape::Discrete) {
            const Engine::InputFrame::ButtonState& btn = GetButtonState(binding.source);
            state.pressed |= btn.pressed;
            state.down |= btn.down;
            state.released |= btn.released;
        }
        else if (binding.shape == BindingShape::Axis2DComposite) {
            const auto Down = [&GetButtonState](const BindingSource& src) -> bool { return GetButtonState(src).down; };
            state.axis.x += (Down(binding.composite.right) ? 1.0f : 0.0f) - (Down(binding.composite.left) ? 1.0f : 0.0f);
            state.axis.y += (Down(binding.composite.up) ? 1.0f : 0.0f) - (Down(binding.composite.down) ? 1.0f : 0.0f);
        }
        else {
            const auto AxisValue = [&frame](const BindingSource& src) -> float {
                switch (src.type) {
                    case BindingSourceType::GamepadAxis: return frame.GetGamepadAxis(src.gamepadAxis);
                    case BindingSourceType::MouseDeltaX: return frame.mouseXDelta;
                    case BindingSourceType::MouseDeltaY: return frame.mouseYDelta;
                    case BindingSourceType::MouseWheelX: return frame.mouseWheelDelta.x;
                    case BindingSourceType::MouseWheelY: return frame.mouseWheelDelta.y;
                    default: return 0.0f;
                }
            };
            state.axis.x += AxisValue(binding.stick.x);
            state.axis.y += AxisValue(binding.stick.y);
        }
    }

    for (ScriptedAction& scripted : input.scripted) {
        const size_t* idx = input.actionIndex.Find(scripted.action);
        if (!idx) { continue; }
        Engine::ActionState& state = input.actionStates[*idx];
        state.axis = scripted.axis;
        state.down = scripted.bDown;
        state.pressed = scripted.bDown && !scripted.bWasDown;
        state.released = !scripted.bDown && scripted.bWasDown;
        scripted.bWasDown = scripted.bDown;
    }
}
} // Engine
