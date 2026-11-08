//
// Created by William on 2026-11-08.
//

#include "toast.h"

#include "engine/include/engine_context.h"
#include "utils/logging/log.h"

namespace Engine
{
void Toast(EngineContext* ctx, Origin origin, ToastDesc desc)
{
    switch (desc.level) {
        case ToastLevel::Info: LOG_INFO(Engine, "{}", desc.text.c_str()); break;
        case ToastLevel::Warn: LOG_WARN(Engine, "{}", desc.text.c_str()); break;
        case ToastLevel::Error: LOG_ERROR(Engine, "{}", desc.text.c_str()); break;
    }
#if WILL_EDITOR
    std::lock_guard lock(ctx->toasts.mutex);
    if (ctx->toasts.pending.IsFull()) { ctx->toasts.pending.RemoveAt(0); }
    ctx->toasts.pending.PushBack(PendingToast{.desc = std::move(desc), .origin = origin});
#endif
}

void Toast(EngineContext* ctx, ToastLevel level, const char* text, float seconds)
{
    Toast(ctx, Origin::Engine, ToastDesc{.level = level, .text = Core::InlineString<256>(text), .seconds = seconds});
}

void CollectToasts(EngineContext* ctx)
{
    std::lock_guard lock(ctx->toasts.mutex);
    for (PendingToast& pending : ctx->toasts.pending) {
        if (ctx->toasts.active.IsFull()) { ctx->toasts.active.RemoveAt(0); }
        ctx->toasts.active.PushBack(ActiveToast{.desc = std::move(pending.desc), .origin = pending.origin, .id = ctx->toasts.nextId++});
    }
    ctx->toasts.pending.Clear();
}

void ClearGameToasts(EngineContext* ctx)
{
    std::lock_guard lock(ctx->toasts.mutex);
    for (size_t i = ctx->toasts.pending.Size(); i-- > 0;) {
        if (ctx->toasts.pending[i].origin == Origin::Game) { ctx->toasts.pending.RemoveAt(i); }
    }
    for (size_t i = ctx->toasts.active.Size(); i-- > 0;) {
        if (ctx->toasts.active[i].origin == Origin::Game) { ctx->toasts.active.RemoveAt(i); }
    }
}
}
