//
// Created by William on 2026-09-05.
//

#include "mcp_call_internal.h"

#include <cassert>

namespace Engine::MCP
{
static int32_t FindArg(const Call::Impl& impl, const char* key)
{
    return impl.args ? impl.args->Find(impl.argsToken, key) : -1;
}

bool Call::HasArg(const char* key) const
{
    return FindArg(*impl, key) >= 0;
}

const char* Call::GetString(const char* key, const char* fallback) const
{
    return impl->args ? impl->args->GetString(FindArg(*impl, key), fallback) : fallback;
}

int64_t Call::GetInt(const char* key, const int64_t fallback) const
{
    double value = 0.0;
    return impl->args && impl->args->GetNumber(FindArg(*impl, key), value) ? static_cast<int64_t>(value) : fallback;
}

double Call::GetFloat(const char* key, const double fallback) const
{
    double value = 0.0;
    return impl->args && impl->args->GetNumber(FindArg(*impl, key), value) ? value : fallback;
}

bool Call::GetBool(const char* key, const bool fallback) const
{
    return impl->args ? impl->args->GetBool(FindArg(*impl, key), fallback) : fallback;
}

uint32_t Call::GetArraySize(const char* key) const
{
    if (!impl->args) { return 0; }
    const JsonToken* token = impl->args->Get(FindArg(*impl, key));
    return token && token->type == JsonType::Array ? static_cast<uint32_t>(token->childCount) : 0;
}

static int32_t FindMember(const Call::Impl& impl, const char* objectKey, const char* key)
{
    const int32_t object = FindArg(impl, objectKey);
    return object >= 0 && impl.args->TypeOf(object) == JsonType::Object ? impl.args->Find(object, key) : -1;
}

bool Call::GetMemberNumber(const char* objectKey, const char* key, double& out) const
{
    return impl->args && impl->args->GetNumber(FindMember(*impl, objectKey, key), out);
}

bool Call::GetMemberBool(const char* objectKey, const char* key, bool& out) const
{
    if (!impl->args) { return false; }
    const int32_t member = FindMember(*impl, objectKey, key);
    if (member < 0 || impl->args->TypeOf(member) != JsonType::Bool) { return false; }
    out = impl->args->GetBool(member, false);
    return true;
}

const char* Call::GetArrayString(const char* key, const uint32_t index, const char* fallback) const
{
    if (!impl->args) { return fallback; }
    const JsonToken* token = impl->args->Get(FindArg(*impl, key));
    if (!token || token->type != JsonType::Array) { return fallback; }
    int32_t child = token->firstChild;
    for (uint32_t i = 0; i < index && child >= 0; ++i) {
        child = impl->args->Get(child)->next;
    }
    return impl->args->GetString(child, fallback);
}

double Call::GetArrayFloat(const char* key, const uint32_t index, const double fallback) const
{
    if (!impl->args) { return fallback; }
    const JsonToken* token = impl->args->Get(FindArg(*impl, key));
    if (!token || token->type != JsonType::Array) { return fallback; }
    int32_t child = token->firstChild;
    for (uint32_t i = 0; i < index && child >= 0; ++i) {
        child = impl->args->Get(child)->next;
    }
    double value = 0.0;
    return impl->args->GetNumber(child, value) ? value : fallback;
}

void Call::SetString(const char* key, const char* value)
{
    impl->result.Key(key);
    impl->result.String(value);
}

void Call::SetInt(const char* key, const int64_t value)
{
    impl->result.Key(key);
    impl->result.Int(value);
}

void Call::SetFloat(const char* key, const double value)
{
    impl->result.Key(key);
    impl->result.Number(value);
}

void Call::SetBool(const char* key, const bool value)
{
    impl->result.Key(key);
    impl->result.Bool(value);
}

void Call::SetNull(const char* key)
{
    impl->result.Key(key);
    impl->result.Null();
}

void Call::BeginObject(const char* key)
{
    impl->result.Key(key);
    impl->result.BeginObject();
}

void Call::BeginArray(const char* key)
{
    impl->result.Key(key);
    impl->result.BeginArray();
}

void Call::PushString(const char* value)
{
    impl->result.String(value);
}

void Call::PushInt(const int64_t value)
{
    impl->result.Int(value);
}

void Call::PushFloat(const double value)
{
    impl->result.Number(value);
}

void Call::PushBool(const bool value)
{
    impl->result.Bool(value);
}

void Call::PushObject()
{
    impl->result.BeginObject();
}

void Call::PushArray()
{
    impl->result.BeginArray();
}

void Call::End()
{
    assert(impl->result.Depth() > 1 && "Call::End: the root object belongs to the dispatcher");
    impl->result.End();
}

void Call::SetError(const char* message)
{
    impl->bError = true;
    impl->errorMessage = Core::InlineString<256>(std::string_view(message));
}
} // Engine::MCP
