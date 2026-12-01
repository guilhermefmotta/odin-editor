#!/usr/bin/env python3
"""A stand-in for `claude -p --input-format stream-json --output-format stream-json` that hits a
usage limit, for the auto-resume tests (CUSTOM_EDITOR_CLAUDE_CMD="python3 fake_claude_limit.py").

The first FAKE_LIMIT_TIMES turns (default 1) end with a usage limit exactly as Claude Code 2.1
reports one: a rate_limit_event "rejected" with resetsAt, the synthetic assistant error
("You've hit your 5-hour limit · resets 8:40pm (Zone)") and an error result. Later turns answer
normally. The reset is FAKE_LIMIT_RESET_IN seconds away (default 5).

FAKE_CLAUDE_LOG (a file) gets one JSON line per thing seen: {"argv": [...]} at start,
{"user": text} per message, {"control": subtype} per control request.
FAKE_CLAUDE_STATE (a file) keeps the turn count across restarts (--resume).
FAKE_LIMIT_EXIT=1: the process exits after the limit (the restart path).
Nothing here talks to a network."""
import json, os, sys, time

log_path = os.environ.get("FAKE_CLAUDE_LOG")
state_path = os.environ.get("FAKE_CLAUDE_STATE")
limit_times = int(os.environ.get("FAKE_LIMIT_TIMES", "1"))
reset_in = int(os.environ.get("FAKE_LIMIT_RESET_IN", "5"))
exit_after_limit = os.environ.get("FAKE_LIMIT_EXIT") == "1"
args = sys.argv[1:]
session = "fake-limit-session"
if "--resume" in args:
    session = args[args.index("--resume") + 1]


def send(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def log(obj):
    if log_path:
        with open(log_path, "a") as f:
            f.write(json.dumps(obj) + "\n")


def turns_done():
    if state_path and os.path.exists(state_path):
        with open(state_path) as f:
            return int(f.read().strip() or "0")
    return 0


def set_turns(n):
    if state_path:
        with open(state_path, "w") as f:
            f.write(str(n))


def reset_text(at):
    t = time.localtime(at)
    hour = t.tm_hour % 12 or 12
    clock = f"{hour}{'' if t.tm_min == 0 else ':%02d' % t.tm_min}{'am' if t.tm_hour < 12 else 'pm'}"
    zone = os.environ.get("FAKE_LIMIT_ZONE", "")
    return f"{clock} ({zone})" if zone else clock


log({"argv": args})
send({"type": "system", "subtype": "init", "session_id": session, "model": "claude-test", "permissionMode": "default",
      "cwd": os.getcwd(), "tools": [], "mcp_servers": []})

while True:
    raw = sys.stdin.readline()
    if not raw:
        break
    raw = raw.strip()
    if not raw:
        continue
    try:
        msg = json.loads(raw)
    except ValueError:
        continue
    if msg.get("type") == "control_request":
        sub = msg.get("request", {}).get("subtype")
        log({"control": sub})
        response = {"subtype": "success", "request_id": msg.get("request_id"), "response": {}}
        if sub == "initialize":
            response["response"] = {"models": [{"value": "default", "displayName": "Test model"}], "current_permission_mode": "default"}
        send({"type": "control_response", "response": response})
        continue
    if msg.get("type") != "user":
        continue
    content = msg.get("message", {}).get("content")
    text = content if isinstance(content, str) else " ".join(b.get("text", "") for b in content or [] if b.get("type") == "text")
    log({"user": text})
    n = turns_done() + 1
    set_turns(n)
    if n <= limit_times:
        at = int(time.time()) + reset_in
        send({"type": "rate_limit_event", "rate_limit_info": {"status": "rejected", "resetsAt": at, "rateLimitType": "five_hour",
              "isUsingOverage": False}, "uuid": f"rl-{n}", "session_id": session})
        said = f"You've hit your 5-hour limit · resets {reset_text(at)}"
        send({"type": "assistant", "error": "rate_limit", "parent_tool_use_id": None, "session_id": session, "uuid": f"a-{n}",
              "message": {"id": f"msg-{n}", "model": "<synthetic>", "role": "assistant", "content": [{"type": "text", "text": said}]}})
        send({"type": "result", "subtype": "success", "is_error": True, "result": said, "num_turns": 1, "duration_ms": 12,
              "total_cost_usd": 0, "session_id": session, "usage": {"input_tokens": 0, "output_tokens": 0}})
        if exit_after_limit:
            sys.exit(0)
        continue
    answer = "Resumed: picking up where I stopped." if n > 1 else "Hello."
    send({"type": "assistant", "parent_tool_use_id": None, "session_id": session, "uuid": f"a-{n}",
          "message": {"id": f"msg-{n}", "model": "claude-test", "role": "assistant", "content": [{"type": "text", "text": answer}]}})
    send({"type": "result", "subtype": "success", "is_error": False, "result": answer, "num_turns": 1, "duration_ms": 20,
          "total_cost_usd": 0.001, "session_id": session, "usage": {"input_tokens": 10, "output_tokens": 5}})
