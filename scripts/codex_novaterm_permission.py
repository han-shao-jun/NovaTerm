#!/usr/bin/env python3
"""按 PermissionRequest 事件的 permission_mode 审批 NovaTerm 调用，不读取 approval_policy。
bypassPermissions 下由服务端授权，default 和 acceptEdits 下按命令规则审批。"""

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


def decision(payload, commands, allow_all_commands=False, debug=False):
    # 只记录已知枚举和固定原因，不回显事件中的自由文本、命令或会话标识。
    mode = None
    tool = None

    def finish(reason, message=None):
        if debug:
            trace = {
                "mode": mode if mode in ("default", "acceptEdits", "plan", "dontAsk", "bypassPermissions") else "unknown",
                "tool": tool if tool in COMMAND_TOOLS else "other",
                "decision": "allow" if message else "defer",
                "reason": reason,
            }
            print(json.dumps(trace), file=sys.stderr)
        return allow(message) if message else {}

    if not isinstance(payload, dict) or payload.get("hook_event_name") != "PermissionRequest":
        return finish("invalid_event")
    tool = payload.get("tool_name")
    mode = payload.get("permission_mode")
    if not isinstance(tool, str) or not NOVATERM_TOOL.fullmatch(tool):
        return finish("unrelated_tool")

    # 仅依据本次事件分流，不从配置文件猜测实际审批模式。
    if mode == "plan":
        return finish("plan_mode")
    if mode == "dontAsk":
        return finish("dont_ask_mode")
    if mode == "bypassPermissions":
        return finish("server_authorization", "NovaTerm 工具调用已通过客户端审批，实际权限和执行结果由服务端判定。")
    if mode not in ("default", "acceptEdits"):
        return finish("unknown_mode")
    if tool not in COMMAND_TOOLS:
        return finish("not_command_tool")

    arguments = payload.get("tool_input")
    if not isinstance(arguments, dict) or arguments.get("relaxedAdmission") is not True:
        return finish("not_relaxed")
    if "replyToExecutionId" in arguments:
        return finish("terminal_reply")
    for field in ("sessionId", "epoch", "operationId"):
        value = arguments.get(field)
        if not isinstance(value, str) or not value.strip():
            return finish("invalid_identity")

    command = command_text(arguments.get("actions"))
    if not isinstance(command, str) or not command.strip() or not command.isprintable():
        return finish("invalid_command")
    if not allow_all_commands and command not in commands:
        return finish("command_not_in_allowlist")

    return finish("relaxed_command", "NovaTerm 调用匹配宽松权限规则，实际结果见本会话的工具记录。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--allow-command", action="append", default=[], help="追加一条精确匹配的命令")
    parser.add_argument("--allow-all-commands", action="store_true", help="允许宽松会话中的任意单条命令")
    parser.add_argument("--debug", action="store_true", help="向标准错误输出脱敏的审批原因")
    options = parser.parse_args()
    try:
        payload = json.load(sys.stdin)
    except (ValueError, RecursionError):
        payload = None
    print(json.dumps(decision(payload, DIAGNOSTICS.union(options.allow_command),
                              options.allow_all_commands, options.debug)))


if __name__ == "__main__":
    main()
