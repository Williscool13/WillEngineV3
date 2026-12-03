//
// Created by William on 2026-09-04.
//

#ifndef WILL_ENGINE_MCP_SERVER_H
#define WILL_ENGINE_MCP_SERVER_H

#if WILL_MCP

#include <atomic>
#include <cstdint>
#include <thread>

#include "engine/launch/launch_args.h"

namespace Core
{
class MemoryManager;
}

namespace Engine
{
struct EngineContext;
struct EngineState;
}

namespace Engine::MCP
{
inline constexpr int32_t DEFAULT_PORT = 8787;
inline constexpr Args::ArgDesc ARG_MCP_PORT = Args::IntArg("mcp-port", DEFAULT_PORT, "MCP listen port; the editor always listens, other builds only when this is given");

struct ServerImpl;

/**
 * Localhost-only JSON-RPC listener speaking the MCP wire protocol.
 * Owns a dedicated thread outside the enkiTS pool; never registered as an external task thread.
 * Tools flagged bNeedsDrain are queued by the socket thread and run inside Drain() on the engine thread.
 */
class MCPServer
{
public:
    explicit MCPServer(Core::MemoryManager& memoryManager_);

    ~MCPServer();

    MCPServer(const MCPServer&) = delete;
    MCPServer& operator=(const MCPServer&) = delete;

    /** Binds 127.0.0.1 only. Bind failure is logged, not fatal; check IsListening. */
    void Start(int32_t port, EngineContext* ctx, EngineState* state);

    /** Engine thread, once per frame. Runs every queued tool call to completion and wakes its waiting socket thread. */
    void Drain(EngineContext* ctx, EngineState* state) const;

    void RequestShutdown();

    void Join();

    [[nodiscard]] bool IsListening() const { return bListening.load(std::memory_order_acquire); }

    [[nodiscard]] int32_t GetPort() const { return boundPort; }

private:
    void ThreadMain(int32_t port);

    Core::MemoryManager& memoryManager;
    ServerImpl* impl{};
    std::atomic<bool> bShouldExit{false};
    std::atomic<bool> bListening{false};
    int32_t boundPort{0};
    std::jthread thisThread;
};
} // Engine::MCP

#endif // WILL_MCP

#endif //WILL_ENGINE_MCP_SERVER_H
