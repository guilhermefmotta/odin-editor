#!/usr/bin/env python3
"""A fake `claude` CLI that keeps working, for the Agents Board's live lane (screenshots, UI tests).
Nothing here talks to a network or to the real Claude Code.

Each user message starts a turn that never ends on its own: the system init, a Bash step that runs
(its tool_use, no result), a background subagent (task_started / task_progress) and, when the prompt
says "permission", a permission request (can_use_tool) left for the user. The turn's lines go to
$HOME/.claude/projects/<slug>/<session>.jsonl as Claude Code writes them. An interrupt ends it."""
import json, os, sys, time

args = sys.argv[1:]
home = os.environ.get("HOME", "/tmp")


def arg(name):
    return args[args.index(name) + 1] if name in args and args.index(name) + 1 < len(args) else None


if "--input-format" not in args:
    sys.stdin.read()
    print("TITLE: Fake title\n\nA fake description.")
    sys.exit(0)

cwd = os.getcwd()
session = arg("--resume") or "fake-board-%d" % os.getpid()
slug = "".join(c if c.isalnum() else "-" for c in cwd)
folder = os.path.join(home, ".claude", "projects", slug)
os.makedirs(folder, exist_ok=True)
transcript = os.path.join(folder, session + ".jsonl")


def send(obj):
    sys.stdout.write(json.dumps(dict(obj, session_id=session)) + "\n")
    sys.stdout.flush()


def keep(obj):
    obj = dict(obj, sessionId=session, cwd=cwd, gitBranch="main", timestamp=time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime()))
    with open(transcript, "a") as f:
        f.write(json.dumps(obj) + "\n")


def turn(prompt, n):
    send({"type": "system", "subtype": "init", "cwd": cwd, "model": "claude-opus-5-5", "permissionMode": "default", "tools": ["Bash", "Agent"]})
    keep({"type": "user", "message": {"role": "user", "content": prompt}})
    usage = {"input_tokens": 12400, "output_tokens": 860}
    agent = {"type": "assistant", "message": {"id": "msg_a%d" % n, "role": "assistant", "model": "claude-opus-5-5", "usage": usage, "content": [
        {"type": "tool_use", "id": "toolu_agent_%d" % n, "name": "Agent",
         "input": {"description": "Audit the error messages", "prompt": "Audit the error messages of the CLI", "subagent_type": "revi", "run_in_background": True}}]}}
    send(agent)
    keep(agent)
    launched = {"type": "user", "message": {"role": "user", "content": [{"type": "tool_result", "tool_use_id": "toolu_agent_%d" % n,
                                                                         "content": "Async agent launched successfully.\nagentId: sub%d" % n}]}}
    send(launched)
    keep(launched)
    send({"type": "system", "subtype": "task_started", "task_id": "sub%d" % n, "tool_use_id": "toolu_agent_%d" % n,
          "description": "Audit the error messages", "task_type": "local_agent"})
    send({"type": "system", "subtype": "task_progress", "task_id": "sub%d" % n, "tool_use_id": "toolu_agent_%d" % n,
          "description": "Reading src/cli/errors.rs", "last_tool_name": "Read", "usage": {"total_tokens": 8200, "tool_uses": 5}})
    if "permission" in prompt:
        send({"type": "control_request", "request_id": "perm-%d" % n, "request": {"subtype": "can_use_tool", "tool_name": "Bash",
              "input": {"command": "git push origin main", "description": "Push the fix"}, "tool_use_id": "toolu_push_%d" % n}})
        return
    bash = {"type": "assistant", "message": {"id": "msg_b%d" % n, "role": "assistant", "model": "claude-opus-5-5", "usage": usage, "content": [
        {"type": "tool_use", "id": "toolu_bash_%d" % n, "name": "Bash", "input": {"command": "cargo test --workspace", "description": "Run the test suite"}}]}}
    send(bash)
    keep(bash)


n = 0
while True:
    line = sys.stdin.readline()
    if not line:
        sys.exit(0)
    try:
        msg = json.loads(line)
    except ValueError:
        continue
    kind = msg.get("type")
    if kind == "control_request":
        sub = msg.get("request", {}).get("subtype")
        body = {}
        if sub == "initialize":
            body = {"models": [{"value": "default", "displayName": "Default (Opus 5.5)", "resolvedModel": "claude-opus-5-5"}],
                    "current_permission_mode": "default", "commands": []}
        send({"type": "control_response", "response": {"subtype": "success", "request_id": msg.get("request_id"), "response": body}})
        if sub == "interrupt":
            send({"type": "result", "subtype": "error_during_execution", "is_error": True, "duration_ms": 1000, "num_turns": 1, "total_cost_usd": 0.0,
                  "usage": {"input_tokens": 1, "output_tokens": 1}})
    elif kind == "user":
        content = msg.get("message", {}).get("content")
        prompt = " ".join(c.get("text", "") for c in content if isinstance(c, dict)) if isinstance(content, list) else str(content)
        n += 1
        turn(prompt, n)
