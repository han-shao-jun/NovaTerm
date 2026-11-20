#!/usr/bin/env python3
"""Codex PermissionRequest 策略，按完整命令文本匹配 NovaTerm 的宽松调用。"""

import argparse
import json
import sys


TOOLS = (
    "mcp__novaterm__novaterm_interact_terminal",
    "mcp__novaterm__novaterm_start_task",
)
DIAGNOSTICS = frozenset({"pwd", "ls", "whoami", "id", "hostname", "uname", "uname -a", "uptime"})


def decision(payload, commands):
    if not isinstance(payload, dict) or payload.get("hook_event_name") != "PermissionRequest":
        return {}
    if payload.get("tool_name") not in TOOLS or payload.get("permission_mode") not in ("default", "acceptEdits"):
        return {}

    arguments = payload.get("tool_input")
    if not isinstance(arguments, dict) or arguments.get("relaxedAdmission") is not True:
        return {}
    if "replyToExecutionId" in arguments:
        return {}
    for field in ("sessionId", "epoch", "operationId"):
        value = arguments.get(field)
        if not isinstance(value, str) or not value:
            return {}

    actions = arguments.get("actions")
    if not isinstance(actions, list) or len(actions) != 1:
        return {}
    action = actions[0]
    if not isinstance(action, dict) or action.keys() != {"type", "command"} or action["type"] != "command":
        return {}
    command = action["command"]
    if not isinstance(command, str) or not command.isprintable() or command not in commands:
        return {}

    return {
        "systemMessage": "NovaTerm 调用匹配宽松权限规则，实际结果见本会话的工具记录。",
        "hookSpecificOutput": {
            "hookEventName": "PermissionRequest",
            "decision": {"behavior": "allow"},
        },
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--allow-command", action="append", default=[], help="追加一条精确匹配的命令")
    options = parser.parse_args()
    try:
        payload = json.load(sys.stdin)
    except (ValueError, RecursionError):
        payload = None
    print(json.dumps(decision(payload, DIAGNOSTICS.union(options.allow_command))))


if __name__ == "__main__":
    main()
