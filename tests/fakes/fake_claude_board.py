#!/usr/bin/env python3
"""A fake `claude` CLI that keeps working, for the Agents Board's live lane (screenshots, UI tests).
Nothing here talks to a network or to the real Claude Code.

Each user message starts a turn that never ends on its own: the system init, a Bash step that runs
(its tool_use, no result), a background subagent (task_started / task_progress) and, when the prompt
says "permission", a permission request (can_use_tool) left for the user. The turn's lines go to
$HOME/.claude/projects/<slug>/<session>.jsonl as Claude Code writes them. An interrupt ends it."""
import json, os, sys, threading, time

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


lock = threading.Lock()


def send(obj):
    with lock:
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
    # a background shell whose output grows (the Background drawer's live tail)
    out_dir = os.path.join(home, "tmp")
    os.makedirs(out_dir, exist_ok=True)
    out_file = os.path.join(out_dir, "shell%d-%d.output" % (os.getpid(), n))
    shell = {"type": "assistant", "message": {"id": "msg_s%d" % n, "role": "assistant", "model": "claude-opus-5-5", "usage": usage, "content": [
        {"type": "tool_use", "id": "toolu_shell_%d" % n, "name": "Bash",
         "input": {"command": "npm run dev -- --port 5173", "description": "Start the dev server", "run_in_background": True}}]}}
    send(shell)
    keep(shell)
    started = {"type": "user", "message": {"role": "user", "content": [{"type": "tool_result", "tool_use_id": "toolu_shell_%d" % n,
               "content": "Command running in background with ID: shell%d. Output is being written to: %s" % (n, out_file)}]}}
    send(started)
    keep(started)

    def write_output():
        with open(out_file, "a") as f:
            f.write("> sample-app@1.0.0 dev\n> vite --port 5173\n\n")
            for i in range(10000):
                f.write("  VITE ready in %d ms \u00b7 [hmr] update /src/App.tsx (%d)\n" % (300 + i, i))
                f.flush()
                time.sleep(0.5)
    threading.Thread(target=write_output, daemon=True).start()
    if "permission" in prompt:
        # a second background command that fails a few seconds later (its exit in the drawer)
        lint = {"type": "assistant", "message": {"id": "msg_l%d" % n, "role": "assistant", "model": "claude-opus-5-5", "usage": usage, "content": [
            {"type": "tool_use", "id": "toolu_lint_%d" % n, "name": "Bash",
             "input": {"command": "npm run lint", "description": "Lint the upload module", "run_in_background": True}}]}}
        send(lint)
        lint_file = os.path.join(out_dir, "lint%d-%d.output" % (os.getpid(), n))
        with open(lint_file, "w") as f:
            f.write("> eslint src/upload\n\nsrc/upload/retry.ts\n  41:7  error  'attempt' is assigned a value but never used  no-unused-vars\n\n\u2716 1 problem (1 error, 0 warnings)\n")
        send({"type": "user", "message": {"role": "user", "content": [{"type": "tool_result", "tool_use_id": "toolu_lint_%d" % n,
              "content": "Command running in background with ID: lint%d. Output is being written to: %s" % (n, lint_file)}]}})

        def fail_later():
            time.sleep(2.0)
            send({"type": "system", "subtype": "task_notification", "task_id": "lint%d" % n, "tool_use_id": "toolu_lint_%d" % n, "status": "failed",
                  "summary": "Background command \"Lint the upload module\" failed with exit code 1", "output_file": lint_file})
        threading.Thread(target=fail_later, daemon=True).start()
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
