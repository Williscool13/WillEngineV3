"""Claude Code PreToolUse hook: engine documents (.wscene/.wprefab/.wmaterial/.wtextmaterial/.wprofile/.wconfig) are written only through scripts/tools/locked_file.py."""
import json
import os
import re
import sys

EXT = r"\.(?:wscene|wprefab|wmaterial|wtextmaterial|wprofile|wconfig)\b"
EXT_RE = re.compile(EXT, re.I)
SHELL_WRITE_RES = [
    re.compile(r">>?\s*['\"]?[^\s'\"|;&]*" + EXT, re.I),
    re.compile(r"\bsed\b[^|;&]*\s-i", re.I),
    re.compile(r"\b(?:Set-Content|Add-Content|Out-File|Copy-Item|Move-Item|tee)\b", re.I),
    re.compile(r"\b(?:cp|mv)\s", re.I),
]
PY_WRITE_RE = re.compile(r"open\([^)]*['\"](?:w|a|wb|ab|r\+|w\+)\\?['\"]|\.write_(?:text|bytes)\(|shutil\.(?:copy\w*|move)\(|os\.replace\(|os\.rename\(", re.I)
HELP = "Engine documents (.wscene/.wprefab/.wmaterial/.wtextmaterial/.wprofile/.wconfig) must be written through scripts/tools/locked_file.py (sys.path.insert to scripts/tools, then `with locked_file(path) as doc:`), so an editor holding unsaved edits refuses the write."


def deny(reason):
    print(json.dumps({"hookSpecificOutput": {"hookEventName": "PreToolUse", "permissionDecision": "deny", "permissionDecisionReason": reason}}))
    sys.exit(0)


def script_violates(text):
    return bool(EXT_RE.search(text)) and bool(PY_WRITE_RE.search(text)) and "locked_file" not in text


def main():
    payload = json.load(sys.stdin)
    tool = payload.get("tool_name", "")
    tool_input = payload.get("tool_input", {}) or {}
    cwd = payload.get("cwd") or os.getcwd()

    if tool in ("Write", "Edit", "NotebookEdit"):
        path = tool_input.get("file_path") or tool_input.get("notebook_path") or ""
        if EXT_RE.search(path):
            deny(f"Direct {tool} of {os.path.basename(path)} is blocked. {HELP}")
        return

    if tool not in ("Bash", "PowerShell"):
        return
    command = tool_input.get("command", "") or ""

    if EXT_RE.search(command) and "python" not in command.lower():
        for pattern in SHELL_WRITE_RES:
            if pattern.search(command):
                deny(f"Shell write to an engine document is blocked. {HELP}")

    if "python" in command.lower():
        if script_violates(command):
            deny(f"Inline Python writing an engine document without locked_file is blocked. {HELP}")
        for token in re.findall(r"[\"']?([^\s\"']+\.py)\b", command):
            token = os.path.expandvars(token)
            candidate = token if os.path.isabs(token) else os.path.join(cwd, token)
            if not os.path.isfile(candidate) or os.path.basename(candidate) in ("locked_file.py", "guard_document_writes.py"):
                continue
            try:
                text = open(candidate, encoding="utf8", errors="replace").read()
            except OSError:
                continue
            if script_violates(text):
                deny(f"{os.path.basename(candidate)} writes an engine document without locked_file. {HELP}")


if __name__ == "__main__":
    main()
