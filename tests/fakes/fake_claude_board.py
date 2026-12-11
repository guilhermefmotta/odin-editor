#!/usr/bin/env python3
"""A fake `claude` CLI that keeps working, for the Agents Board's live lane (screenshots, UI tests).
Nothing here talks to a network or to the real Claude Code.

Each user message starts a turn that never ends on its own: the system init, a Bash step that runs
(its tool_use, no result), a background subagent (task_started / task_progress) and, when the prompt
says "permission", a permission request (can_use_tool) left for the user. The turn's lines go to
$HOME/.claude/projects/<slug>/<session>.jsonl as Claude Code writes them. An interrupt ends it.

A prompt that says "agents" starts three background agents instead (the Background panel): Fixo, who
asks for a permission; Revi, who edits files and starts a background shell of its own (its output
grows); Testa, who finishes a moment later with a report. The main agent starts a dev server of its
own (an "other job") and keeps running its tests."""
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


def agents_turn(n):
    out_dir = os.path.join(home, "tmp")
    os.makedirs(out_dir, exist_ok=True)
    usage = {"input_tokens": 12400, "output_tokens": 860}

    def call(mid, tid, name, inp, parent=None):
        line = {"type": "assistant", "message": {"id": mid, "role": "assistant", "model": "claude-opus-5-5", "usage": usage,
                                                 "content": [{"type": "tool_use", "id": tid, "name": name, "input": inp}]}}
        if parent:
            line["parent_tool_use_id"] = parent
        send(line)
        if not parent:
            keep(line)

    def result(tid, text, parent=None):
        line = {"type": "user", "message": {"role": "user", "content": [{"type": "tool_result", "tool_use_id": tid, "content": text}]}}
        if parent:
            line["parent_tool_use_id"] = parent
        send(line)
        if not parent:
            keep(line)

    def said(text, parent):
        send({"type": "assistant", "parent_tool_use_id": parent, "message": {"id": "t" + parent, "role": "assistant", "model": "claude-opus-5-5",
              "usage": usage, "content": [{"type": "text", "text": text}]}})

    def agent(key, kind, description):
        tid = "toolu_%s_%d" % (key, n)
        call("msg_%s%d" % (key, n), tid, "Agent", {"description": description, "prompt": description, "subagent_type": kind, "run_in_background": True})
        result(tid, "Async agent launched successfully.\nagentId: %s%d" % (key, n))
        send({"type": "system", "subtype": "task_started", "task_id": "%s%d" % (key, n), "tool_use_id": tid, "description": description,
              "task_type": "local_agent", "subagent_type": kind})
        return tid

    # Revi: reads, edits, starts the tests in the background, says what it found
    revi = agent("revi", "revi", "Audit the error messages of the CLI")
    call("r1", "toolu_rr_%d" % n, "Read", {"file_path": os.path.join(cwd, "src/cli/errors.rs")}, revi)
    call("r2", "toolu_rg_%d" % n, "Grep", {"pattern": "eprintln!", "path": "src"}, revi)
    call("r3", "toolu_re_%d" % n, "Edit", {"file_path": os.path.join(cwd, "src/cli/errors.rs"), "old_string": "a", "new_string": "b"}, revi)
    call("r4", "toolu_re2_%d" % n, "Edit", {"file_path": os.path.join(cwd, "src/cli/main.rs"), "old_string": "a", "new_string": "b"}, revi)
    shell_file = os.path.join(out_dir, "revi%d-%d.output" % (os.getpid(), n))
    call("r5", "toolu_rsh_%d" % n, "Bash", {"command": "cargo test -p cli -- errors", "description": "Run the CLI's error tests", "run_in_background": True}, revi)
    result("toolu_rsh_%d" % n, "Command running in background with ID: rsh%d. Output is being written to: %s" % (n, shell_file), revi)
    said("Three messages name the wrong flag; fixing them and running the CLI tests.", revi)
    send({"type": "system", "subtype": "task_progress", "task_id": "revi%d" % n, "tool_use_id": revi, "description": "Audit the error messages of the CLI",
          "usage": {"total_tokens": 18400, "tool_uses": 7}})

    def grow():
        with open(shell_file, "a") as f:
            f.write("   Compiling cli v0.4.0\n")
            for i in range(10000):
                f.write("test errors::flag_%02d ... ok\n" % i)
                f.flush()
                time.sleep(0.7)
    threading.Thread(target=grow, daemon=True).start()

    # Fixo: reads, edits, asks to push
    fixo = agent("fixo", "fixo", "Fix the flaky upload retry test")
    call("f1", "toolu_fr_%d" % n, "Read", {"file_path": os.path.join(cwd, "src/upload/retry.rs")}, fixo)
    call("f2", "toolu_fe_%d" % n, "Edit", {"file_path": os.path.join(cwd, "src/upload/retry.rs"), "old_string": "a", "new_string": "b"}, fixo)
    send({"type": "system", "subtype": "task_progress", "task_id": "fixo%d" % n, "tool_use_id": fixo, "description": "Fix the flaky upload retry test",
          "usage": {"total_tokens": 9600, "tool_uses": 4}})
    send({"type": "control_request", "request_id": "perm-fixo-%d" % n, "request": {"subtype": "can_use_tool", "tool_name": "Bash",
          "input": {"command": "git push origin fix/upload-retry", "description": "Push the fix"}, "tool_use_id": "toolu_fpush_%d" % n,
          "agent_id": "fixo%d" % n}})

    # Testa: done a moment later, with its report
    testa = agent("testa", "testa", "Write tests for the config loader")
    call("t1", "toolu_tw_%d" % n, "Write", {"file_path": os.path.join(cwd, "tests/config_loader.rs"), "content": "..."}, testa)
    call("t2", "toolu_tb_%d" % n, "Bash", {"command": "cargo test --test config_loader", "description": "Run the new tests"}, testa)

    def finish():
        time.sleep(1.5)
        send({"type": "system", "subtype": "task_notification", "task_id": "testa%d" % n, "tool_use_id": testa, "status": "completed",
              "summary": "Agent \"Write tests for the config loader\" completed",
              "result": "Added 9 tests for the config loader (tests/config_loader.rs); all pass.\nCovers missing files, bad TOML and env overrides.\nagentId: testa%d" % n,
              "usage": {"total_tokens": 22100, "tool_uses": 11, "duration_ms": 94000}})
    threading.Thread(target=finish, daemon=True).start()

    # the main agent: a dev server of its own (another job), its tests in front
    dev_file = os.path.join(out_dir, "dev%d-%d.output" % (os.getpid(), n))
    with open(dev_file, "w", newline="\n") as f:
        f.write("> sample-app@1.0.0 dev\n  VITE ready in 312 ms\n  Local: http://localhost:5173/\n")
    call("msg_dev%d" % n, "toolu_dev_%d" % n, "Bash", {"command": "npm run dev -- --port 5173", "description": "Start the dev server", "run_in_background": True})
    result("toolu_dev_%d" % n, "Command running in background with ID: dev%d. Output is being written to: %s" % (n, dev_file))
    call("msg_main%d" % n, "toolu_main_%d" % n, "Bash", {"command": "cargo test --workspace", "description": "Run the test suite"})


def turn(prompt, n):
    if "agents" in prompt:
        send({"type": "system", "subtype": "init", "cwd": cwd, "model": "claude-opus-5-5", "permissionMode": "default", "tools": ["Bash", "Agent"]})
        keep({"type": "user", "message": {"role": "user", "content": prompt}})
        agents_turn(n)
        return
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
        with open(lint_file, "w", newline="\n") as f:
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
