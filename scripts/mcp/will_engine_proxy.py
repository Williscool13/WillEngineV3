"""stdio MCP server that Claude Code launches; relays to the editor's HTTP MCP server, connecting per request.

The editor coming and going is invisible to the client: the tool list is served from the last one the engine
reported (cached in .claude/mcp_tools_cache.json), calls while it is down return an error result, and a changed
list (engine start, game.dll hot reload) is announced with notifications/tools/list_changed.
"""

import argparse
import http.client
import json
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CACHE_PATH = ROOT / ".claude" / "mcp_tools_cache.json"
HOST = "127.0.0.1"
POLL_SECONDS = 3.0
LIST_TIMEOUT_SECONDS = 5.0
CALL_TIMEOUT_SECONDS = 120.0
DEFAULT_PROTOCOL_VERSION = "2025-06-18"

stdoutLock = threading.Lock()
toolsLock = threading.Lock()
tools = []
bInitialized = False
port = 8787


def Send(message):
    line = json.dumps(message, ensure_ascii=False, separators=(",", ":"))
    with stdoutLock:
        sys.stdout.write(line + "\n")
        sys.stdout.flush()


def Post(body, timeout):
    """@return (response bytes, None) or (None, reason)."""
    connection = http.client.HTTPConnection(HOST, port, timeout=timeout)
    try:
        connection.request("POST", "/mcp", body, {"Content-Type": "application/json", "Accept": "application/json"})
        return connection.getresponse().read(), None
    except ConnectionRefusedError:
        return None, f"The engine is not running (nothing listening on {HOST}:{port}). Start the editor and retry."
    except TimeoutError:
        return None, f"The engine did not answer within {timeout:.0f} s."
    except OSError as e:
        return None, f"Could not reach the engine on {HOST}:{port}: {e}"
    finally:
        connection.close()


def LoadCache():
    try:
        return json.loads(CACHE_PATH.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []


def SaveCache(toolList):
    CACHE_PATH.parent.mkdir(parents=True, exist_ok=True)
    CACHE_PATH.write_text(json.dumps(toolList, ensure_ascii=False, indent=1), encoding="utf-8")


def RefreshTools():
    global tools
    data, _ = Post(b'{"jsonrpc":"2.0","id":0,"method":"tools/list"}', LIST_TIMEOUT_SECONDS)
    if data is None:
        return
    try:
        fresh = json.loads(data)["result"]["tools"]
    except (ValueError, KeyError, TypeError):
        return
    with toolsLock:
        if fresh == tools:
            return
        tools = fresh
    SaveCache(fresh)
    if bInitialized:
        Send({"jsonrpc": "2.0", "method": "notifications/tools/list_changed"})


def PollLoop():
    while True:
        RefreshTools()
        time.sleep(POLL_SECONDS)


def Reply(requestId, result):
    Send({"jsonrpc": "2.0", "id": requestId, "result": result})


def ForwardCall(requestId, rawLine):
    data, reason = Post(rawLine, CALL_TIMEOUT_SECONDS)
    if data is None:
        Reply(requestId, {"content": [{"type": "text", "text": reason}], "isError": True})
        return
    try:
        Send(json.loads(data))
    except ValueError:
        Reply(requestId, {"content": [{"type": "text", "text": "The engine returned a response that is not JSON."}], "isError": True})


def HandleMessage(rawLine):
    global bInitialized
    try:
        message = json.loads(rawLine)
    except ValueError:
        Send({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}})
        return
    method = message.get("method")
    requestId = message.get("id")

    if method == "notifications/initialized":
        bInitialized = True
        return
    if requestId is None:
        return

    if method == "initialize":
        requested = (message.get("params") or {}).get("protocolVersion") or DEFAULT_PROTOCOL_VERSION
        Reply(requestId, {
            "protocolVersion": requested,
            "capabilities": {"tools": {"listChanged": True}},
            "serverInfo": {"name": "will-engine", "version": "proxy"},
        })
    elif method == "ping":
        Reply(requestId, {})
    elif method == "tools/list":
        with toolsLock:
            Reply(requestId, {"tools": tools})
    elif method == "tools/call":
        threading.Thread(target=ForwardCall, args=(requestId, rawLine), daemon=True).start()
    else:
        Send({"jsonrpc": "2.0", "id": requestId, "error": {"code": -32601, "message": "Method not found"}})


def Main():
    global tools, port
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=8787, help="the editor's --mcp-port")
    port = parser.parse_args().port

    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    tools = LoadCache()
    threading.Thread(target=PollLoop, daemon=True).start()

    for line in sys.stdin:
        line = line.strip()
        if line:
            HandleMessage(line.encode("utf-8"))


if __name__ == "__main__":
    Main()
