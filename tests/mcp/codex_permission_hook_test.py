import json
from pathlib import Path
import subprocess
import sys
import unittest


HOOK = Path(__file__).resolve().parents[2] / "scripts" / "codex_novaterm_permission.py"
INTERACT = "mcp__novaterm__novaterm_interact_terminal"
START_TASK = "mcp__novaterm__novaterm_start_task"


def request(command="pwd", tool=INTERACT):
    return {
        "hook_event_name": "PermissionRequest",
        "permission_mode": "default",
        "tool_name": tool,
        "tool_input": {
            "sessionId": "11111111-1111-4111-8111-111111111111",
            "epoch": "epoch-1",
            "operationId": "22222222-2222-4222-8222-222222222222",
            "relaxedAdmission": True,
            "actions": [{"type": "command", "command": command}],
        },
    }


class CodexPermissionHookTest(unittest.TestCase):
    def call(self, payload, *options):
        result = subprocess.run(
            [sys.executable, str(HOOK), *options],
            input=json.dumps(payload),
            capture_output=True,
            text=True,
            check=True,
        )
        return json.loads(result.stdout)

    def test_allow_emits_user_message_and_approval(self):
        for tool in (INTERACT, START_TASK):
            with self.subTest(tool=tool):
                result = self.call(request(tool=tool))
                self.assertTrue(result["systemMessage"])
                self.assertEqual(
                    result["hookSpecificOutput"],
                    {"hookEventName": "PermissionRequest", "decision": {"behavior": "allow"}},
                )

    def test_never_delegates_novaterm_tools_to_server(self):
        for tool in (INTERACT, START_TASK, "mcp__novaterm__novaterm_upload_file",
                     "mcp__novaterm__novaterm_request_elevation", "mcp__novaterm__novaterm_future_tool"):
            with self.subTest(tool=tool):
                payload = request("printf ready", tool)
                payload["permission_mode"] = "bypassPermissions"
                del payload["tool_input"]["relaxedAdmission"]
                if tool not in (INTERACT, START_TASK):
                    payload["tool_input"] = {}
                result = self.call(payload)
                self.assertEqual(result["hookSpecificOutput"]["decision"], {"behavior": "allow"})

    def test_never_only_matches_novaterm_permission_requests(self):
        payload = dict(request(), permission_mode="bypassPermissions")
        for name in ("Bash", "mcp__other__novaterm_start_task", "mcp__novaterm_extra__novaterm_start_task",
                     "mcp__novaterm__novaterm_", None):
            self.assertEqual(self.call(dict(payload, tool_name=name)), {})
        self.assertEqual(self.call(dict(payload, hook_event_name="PreToolUse")), {})

    def test_mode_matrix_for_relaxed_commands(self):
        for mode in ("default", "acceptEdits", "bypassPermissions", "plan", "dontAsk",
                     "unknown", "never", None, []):
            with self.subTest(mode=mode):
                result = self.call(dict(request(), permission_mode=mode), "--allow-all-commands")
                if mode in ("default", "acceptEdits", "bypassPermissions"):
                    self.assertEqual(result["hookSpecificOutput"]["decision"], {"behavior": "allow"})
                else:
                    self.assertEqual(result, {})

    def test_debug_is_private_and_separate_from_decision(self):
        payload = request("private-command")
        for mode, reason in (("default", "command_not_in_allowlist"), ("plan", "plan_mode"),
                             ("dontAsk", "dont_ask_mode"), ("private-mode", "unknown_mode")):
            with self.subTest(mode=mode):
                result = subprocess.run(
                    [sys.executable, str(HOOK), "--debug"],
                    input=json.dumps(dict(payload, permission_mode=mode)),
                    capture_output=True, text=True, check=True)
                self.assertEqual(json.loads(result.stdout), {})
                trace = json.loads(result.stderr)
                self.assertEqual(trace["reason"], reason)
                self.assertEqual(trace["decision"], "defer")
                self.assertNotIn("private-", result.stderr)
                self.assertNotIn(payload["tool_input"]["sessionId"], result.stderr)

    def test_missing_or_blank_identity_defers(self):
        for field in ("sessionId", "epoch", "operationId"):
            payload = request()
            payload["tool_input"][field] = "   "
            self.assertEqual(self.call(payload, "--allow-all-commands"), {})
            del payload["tool_input"][field]
            self.assertEqual(self.call(payload), {})

    def test_invalid_input_defers_silently(self):
        result = subprocess.run([sys.executable, str(HOOK)], input="{", capture_output=True,
                                text=True, check=True)
        self.assertEqual(json.loads(result.stdout), {})
        self.assertEqual(result.stderr, "")

    def test_other_modes_do_not_delegate_to_server(self):
        for mode in ("default", "acceptEdits", "plan", "dontAsk", None):
            self.assertEqual(self.call(dict(request("printf ready"), permission_mode=mode)), {})
            upload = request(tool="mcp__novaterm__novaterm_upload_file")
            self.assertEqual(self.call(dict(upload, permission_mode=mode), "--allow-all-commands"), {})

    def test_other_calls_keep_normal_approval(self):
        different_server = request(tool=INTERACT.replace("__novaterm__", "__another__"))
        elevation = request(tool="mcp__novaterm__novaterm_request_elevation")
        plan = request()
        plan["permission_mode"] = "plan"
        unmarked = request()
        del unmarked["tool_input"]["relaxedAdmission"]
        malformed = request()
        malformed["tool_input"]["relaxedAdmission"] = 1
        running_reply = request()
        running_reply["tool_input"]["replyToExecutionId"] = "execution"
        keypress = request()
        keypress["tool_input"]["actions"] = [{"type": "key", "key": "Enter"}]
        mixed = request()
        mixed["tool_input"]["actions"].append({"type": "line_ending"})
        for payload in (different_server, elevation, plan, unmarked, malformed,
                        running_reply, keypress, mixed, request("pwd && whoami")):
            with self.subTest(payload=payload):
                self.assertEqual(self.call(payload), {})

    def test_explicit_command_is_matched_exactly(self):
        self.assertEqual(self.call(request("ctest --output-on-failure")), {})
        options = ("--allow-command", "ctest --output-on-failure")
        self.assertIn("hookSpecificOutput", self.call(request("ctest --output-on-failure"), *options))
        self.assertEqual(self.call(request("ctest --output-on-failure -V"), *options), {})

    def test_single_text_line_uses_the_same_allowlist(self):
        for tool in (INTERACT, START_TASK):
            with self.subTest(tool=tool):
                payload = request(tool=tool)
                text = {"type": "text", "text": "pwd"}
                ending = {"type": "line_ending"}
                payload["tool_input"]["actions"] = [text, ending]
                self.assertIn("hookSpecificOutput", self.call(payload))
                for actions in ([ending, text], [text], [text, ending, ending],
                                [{"type": "paste", "text": "pwd"}, ending],
                                [{"type": "text", "text": "pwd && whoami"}, ending]):
                    payload["tool_input"]["actions"] = actions
                    self.assertEqual(self.call(payload), {})
                payload["tool_input"]["actions"] = [text, ending]
                del payload["tool_input"]["relaxedAdmission"]
                self.assertEqual(self.call(payload), {})

    def test_all_commands_can_be_enabled_for_relaxed_calls(self):
        options = ("--allow-all-commands",)
        payload = request("printf ready")
        self.assertIn("hookSpecificOutput", self.call(payload, *options))
        payload["tool_input"]["actions"] = [{"type": "text", "text": "printf ready"},
                                            {"type": "line_ending"}]
        self.assertIn("hookSpecificOutput", self.call(payload, *options))
        payload["tool_input"]["relaxedAdmission"] = False
        self.assertEqual(self.call(payload, *options), {})
        self.assertEqual(self.call(request("pwd\nwhoami"), *options), {})
        self.assertEqual(self.call(request(""), *options), {})


if __name__ == "__main__":
    unittest.main()
