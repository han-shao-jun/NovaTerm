#!/usr/bin/env python3
"""Codex PermissionRequest 策略，never 模式交由 NovaTerm 授权，常规模式按命令审批。"""

import argparse
import json
import re
import sys


NOVATERM_TOOL = re.compile(r"mcp__novaterm__novaterm_[a-z0-9]+(?:_[a-z0-9]+)*")
COMMAND_TOOLS = (
    "mcp__novaterm__novaterm_interact_terminal",
    "mcp__novaterm__novaterm_start_task",
)
DIAGNOSTICS = frozenset({"pwd", "ls", "whoami", "id", "hostname", "uname", "uname -a", "uptime"})


def command_text(actions):
    if not isinstance(actions, list):
        return None
    if len(actions) == 1:
        action = actions[0]
        if isinstance(action, dict) and action.keys() == {"type", "command"} and action["type"] == "command":
            return action["command"]
    if len(actions) == 2:
        action, ending = actions
        if (isinstance(action, dict) and action.keys() == {"type", "text"}
                and action["type"] == "text" and ending == {"type": "line_ending"}):
            return action["text"]
    return None


def allow(message):
    return {
        "systemMessage": message,
        "hookSpecificOutput": {
            "hookEventName": "PermissionRequest",
            "decision": {"behavior": "allow"},
        },
    }


def decision(payload, commands, allow_all_commands=False):
    if not isinstance(payload, dict) or payload.get("hook_event_name") != "PermissionRequest":
        return {}
    tool = payload.get("tool_name")
    mode = payload.get("permission_mode")
    # Codex CLI 0.177.4 将 never 映射为 bypassPermissions。
    if mode == "bypassPermissions":
        if isinstance(tool, str) and NOVATERM_TOOL.fullmatch(tool):
            return allow("NovaTerm 工具调用已通过客户端审批，实际权限和执行结果由服务端判定。")
        return {}
    if tool not in COMMAND_TOOLS or mode not in ("default", "acceptEdits"):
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

    command = command_text(arguments.get("actions"))
    if not isinstance(command, str) or not command.strip() or not command.isprintable():
        return {}
    if not allow_all_commands and command not in commands:
        return {}

    return allow("NovaTerm 调用匹配宽松权限规则，实际结果见本会话的工具记录。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--allow-command", action="append", default=[], help="追加一条精确匹配的命令")
    parser.add_argument("--allow-all-commands", action="store_true", help="允许宽松会话中的任意单条命令")
    options = parser.parse_args()
    try:
        payload = json.load(sys.stdin)
    except (ValueError, RecursionError):
        payload = None
    print(json.dumps(decision(payload, DIAGNOSTICS.union(options.allow_command), options.allow_all_commands)))


if __name__ == "__main__":
    main()
