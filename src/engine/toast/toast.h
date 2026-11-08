//
// Created by William on 2026-11-08.
//

#ifndef WILL_ENGINE_TOAST_H
#define WILL_ENGINE_TOAST_H

#include <cstdint>
#include <mutex>

#include "core/containers/inline_function.h"
#include "core/containers/inline_string.h"
#include "core/containers/inline_vector.h"
#include "engine/core/origin.h"

namespace Engine
{
struct EngineContext;
struct EngineState;
class SystemRegistry;

enum class ToastLevel : uint8_t { Info, Warn, Error };

struct ToastDesc
{
    ToastLevel level{ToastLevel::Info};
    Core::InlineString<256> text{};
    float seconds{5.0f};
    Core::InlineString<32> actionLabel{};
    Core::InlineFunction<void(EngineContext*, EngineState*, SystemRegistry&), 320> action{};
};

struct ActiveToast
{
    ToastDesc desc{};
    Origin origin{Origin::Engine};
    float age{0.0f};
    uint32_t id{0};
};

struct PendingToast
{
    ToastDesc desc{};
    Origin origin{Origin::Engine};
};

struct ToastQueue
{
    static constexpr size_t MAX_PENDING = 16;
    static constexpr size_t MAX_ACTIVE = 6;

    std::mutex mutex{};
    Core::InlineVector<PendingToast, MAX_PENDING> pending{};
    Core::InlineVector<ActiveToast, MAX_ACTIVE> active{};
    uint32_t nextId{0};
};

/** Thread-safe. Seconds <= 0 stays until dismissed. */
void Toast(EngineContext* ctx, Origin origin, ToastDesc desc);

void Toast(EngineContext* ctx, ToastLevel level, const char* text, float seconds = 5.0f);

void CollectToasts(EngineContext* ctx);

void ClearGameToasts(EngineContext* ctx);
}

#endif //WILL_ENGINE_TOAST_H
