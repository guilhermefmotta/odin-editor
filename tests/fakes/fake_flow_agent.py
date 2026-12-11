#!/usr/bin/env python3
"""A scripted agent for the flow / delegation tests (docs/flows.md). Nothing here talks to a network
or to a real model. Two shapes:

- `fake_flow_agent.py --acp`: an ACP agent (as codex-acp / gemini --acp): initialize, session/new
  (models in a `model` config option: "gpt-5", "astra"), session/prompt -> updates, then the
  response with its stopReason.
- otherwise: Claude Code's stream-json (`claude -p --input-format stream-json ...`): the initialize
  control request, then one turn per user message: init, text, result.

Directives found in the prompt drive a turn:
  [write:<file>:<text>]   writes <text> + newline to <file> in the working folder (an edit)
  [status:<WORD>]         the report ends with "STATUS: <WORD>"
  [seq:<key>:<A>,<B>,..]  the n-th turn with this key ends with the n-th word (counter in $FAKE_FLOW_STATE)
  [nostatus]              no STATUS line (a reminder then gets "STATUS: READY")
  [say:<text>]            what it says (the summary; a light contract's whole answer)
  [risk:<text>]           a risk in the report
  [stop:<reason>]         ACP: the prompt answers with this stopReason (max_tokens, refusal...)
  [background]            Claude: a background task starts and ends after the turn's result
  [sleep:<s>]             waits before answering
  [perm]                  ACP: asks session/request_permission (to run `ls -la`, the four option kinds) and
                          waits for the answer; the report says the outcome ("permission: selected allow-once")
Every prompt is appended to $FAKE_FLOW_LOG (one JSON line: mode, cwd, prompt)."""
import json, os, re, sys, time

acp = "--acp" in sys.argv
cwd = os.getcwd()
log_path = os.environ.get("FAKE_FLOW_LOG")
state_dir = os.environ.get("FAKE_FLOW_STATE")
session = "fake-flow-%d" % os.getpid()


def send(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def log(prompt):
    if log_path:
        with open(log_path, "a") as f:
            f.write(json.dumps({"mode": "acp" if acp else "claude", "cwd": cwd, "session": session, "prompt": prompt}) + "\n")


def next_in_seq(key, words):
    path = os.path.join(state_dir or cwd, ".fake-seq-" + re.sub(r"[^A-Za-z0-9_-]", "_", key))
    n = 0
    if os.path.exists(path):
        n = int(open(path).read() or "0")
    with open(path, "w", newline="\n") as f:
        f.write(str(n + 1))
    return words[min(n, len(words) - 1)]


def answer(prompt):
    """what the turn does: (report text, files written, stop reason, background)"""
    log(prompt)
    if prompt.startswith("You are the judge"):
        # a judge reads, never writes: it picks the second branch
        return ("Compared them; B is simpler.\nCHOICE: B\nSTATUS: READY\n", [], "end_turn", False)
    m = re.search(r"\[sleep:([0-9.]+)\]", prompt)
    if m:
        time.sleep(float(m.group(1)))
    files = []
    for m in re.finditer(r"\[write:([^:\]]+):([^\]]*)\]", prompt):
        path = os.path.join(cwd, m.group(1))
        d = os.path.dirname(path)
        if d:
            os.makedirs(d, exist_ok=True)
        with open(path, "a", newline="\n") as f:
            f.write(m.group(2) + "\n")
        files.append(m.group(1))
    if "did not end with a STATUS line" in prompt:
        status = "READY"
    elif "[nostatus]" in prompt:
        status = None
    else:
        status = "READY"
        m = re.search(r"\[status:([A-Za-z_]+)\]", prompt)
        if m:
            status = m.group(1)
        m = re.search(r"\[seq:([^:\]]+):([^\]]+)\]", prompt)
        if m:
            status = next_in_seq(m.group(1), m.group(2).split(","))
    stop = "end_turn"
    m = re.search(r"\[stop:([a-z_]+)\]", prompt)
    if m:
        stop = m.group(1)
    m = re.search(r"\[say:([^\]]*)\]", prompt)
    said = m.group(1) if m else "Did the task in %s." % os.path.basename(cwd)
    m = re.search(r"\[risk:([^\]]*)\]", prompt)
    risk = m.group(1) if m else "none"
    if "Answer naturally" in prompt:
        # the light contract (a question): a natural answer, the sections only when they apply
        text = said + "\n"
        if files:
            text += "## Files changed\n%s\n" % "\n".join(files)
        if risk != "none":
            text += "## Risks\n%s\n" % risk
    else:
        text = "## Summary\n%s\n## Files changed\n%s\n## Risks\n%s\n## Open questions\nnone\n" % (
            said, "\n".join(files) if files else "none", risk)
    if status:
        text += "STATUS: %s\n" % status
    return text, files, stop, "[background]" in prompt


def ask_permission():
    """session/request_permission for `ls -la` (as Antigravity asks before a command); the answer's outcome"""
    send({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": session, "update": {
        "sessionUpdate": "tool_call", "toolCallId": "perm-1", "title": "ls -la", "kind": "execute", "status": "pending",
        "rawInput": {"command": "ls -la"}}}})
    send({"jsonrpc": "2.0", "id": 900, "method": "session/request_permission", "params": {"sessionId": session,
          "toolCall": {"toolCallId": "perm-1", "title": "ls -la", "kind": "execute", "rawInput": {"command": "ls -la"}},
          "options": [{"optionId": "allow-once", "name": "Allow", "kind": "allow_once"},
                      {"optionId": "allow-always", "name": "Always allow", "kind": "allow_always"},
                      {"optionId": "reject-once", "name": "Reject", "kind": "reject_once"},
                      {"optionId": "reject-always", "name": "Always reject", "kind": "reject_always"}]}})
    while True:
        line = sys.stdin.readline()
        if not line:
            return "eof"
        reply = json.loads(line)
        if reply.get("id") == 900 and "method" not in reply:
            out = (reply.get("result") or {}).get("outcome") or {}
            if log_path:
                with open(log_path, "a") as f:
                    f.write(json.dumps({"mode": "acp", "permission": out}) + "\n")
            ran = out.get("outcome") == "selected" and str(out.get("optionId", "")).startswith("allow")
            send({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": session, "update": {
                "sessionUpdate": "tool_call_update", "toolCallId": "perm-1", "status": "completed" if ran else "failed",
                "content": [{"type": "content", "content": {"type": "text", "text": "total 0" if ran else "rejected"}}]}}})
            return "%s %s" % (out.get("outcome"), out.get("optionId", ""))
        if reply.get("method") == "session/cancel":
            return "cancelled by the client"


def run_acp():
    global session
    while True:
        line = sys.stdin.readline()
        if not line:
            return
        msg = json.loads(line)
        method, mid = msg.get("method"), msg.get("id")
        if method == "initialize":
            send({"jsonrpc": "2.0", "id": mid, "result": {"protocolVersion": 1, "agentInfo": {"name": "fake-flow-acp", "version": "0"},
                  "agentCapabilities": {"loadSession": True, "promptCapabilities": {"image": False}}}})
        elif method in ("session/new", "session/load", "session/resume"):
            if method != "session/new":
                session = msg["params"]["sessionId"]
            send({"jsonrpc": "2.0", "id": mid, "result": {"sessionId": session,
                  "configOptions": [{"id": "model", "category": "model", "type": "select", "currentValue": "gpt-5",
                                     "options": [{"value": "gpt-5", "name": "GPT-5"}, {"value": "astra", "name": "Astra"}]}]}})
        elif method == "session/prompt":
            prompt = " ".join(b.get("text", "") for b in msg["params"].get("prompt", []) if isinstance(b, dict))
            outcome = ask_permission() if "[perm]" in prompt else None
            text, files, stop, _ = answer(prompt)
            if outcome is not None:
                text = "permission: %s\n%s" % (outcome, text)
            for f in files:
                send({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": session, "update": {
                    "sessionUpdate": "tool_call", "toolCallId": "w-" + f, "title": "Edit " + f, "kind": "edit", "status": "completed",
                    "locations": [{"path": os.path.join(cwd, f)}]}}})
            send({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": session, "update": {
                "sessionUpdate": "usage_update", "used": 1000, "size": 200000, "cost": {"amount": 0.02, "currency": "USD"}}}})
            send({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": session, "update": {
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": text}}}})
            send({"jsonrpc": "2.0", "id": mid, "result": {"stopReason": stop, "usage": {"inputTokens": 500, "outputTokens": 100}}})
        elif method in ("session/set_mode", "session/set_config_option", "session/set_model"):
            send({"jsonrpc": "2.0", "id": mid, "result": {}})
        elif method == "session/cancel":
            pass
        elif mid is not None and method:
            send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": "unknown " + str(method)}})


def run_claude():
    n = [0]
    while True:
        line = sys.stdin.readline()
        if not line:
            return
        line = line.strip()
        if not line:
            continue
        msg = json.loads(line)
        kind = msg.get("type")
        if kind == "control_request":
            sub = msg.get("request", {}).get("subtype")
            body = {}
            if sub == "initialize":
                body = {"models": [{"value": "default", "displayName": "Default (Opus 5.5)", "resolvedModel": "claude-opus-5-5"},
                                   {"value": "claude-fable-5-2", "displayName": "Fable 5.2", "resolvedModel": "claude-fable-5-2"}],
                        "current_permission_mode": "default", "commands": []}
            send({"type": "control_response", "response": {"subtype": "success", "request_id": msg.get("request_id"), "response": body}})
        elif kind == "user":
            content = msg.get("message", {}).get("content")
            prompt = " ".join(c.get("text", "") for c in content if isinstance(c, dict)) if isinstance(content, list) else str(content)
            text, files, _, background = answer(prompt)
            n[0] += 1
            send({"type": "system", "subtype": "init", "session_id": session, "cwd": cwd, "model": "claude-opus-5-5", "permissionMode": "default"})
            for f in files:
                tid = "toolu_w%d_%s" % (n[0], re.sub(r"[^A-Za-z0-9]", "", f))
                send({"type": "assistant", "session_id": session, "message": {"id": "m" + tid, "role": "assistant", "content": [
                    {"type": "tool_use", "id": tid, "name": "Write", "input": {"file_path": os.path.join(cwd, f), "content": "x"}}]}})
                send({"type": "user", "session_id": session, "message": {"role": "user", "content": [
                    {"type": "tool_result", "tool_use_id": tid, "content": "written"}]}})
            if background:
                send({"type": "system", "subtype": "task_started", "task_id": "bg1", "tool_use_id": "toolu_bg1", "description": "background check",
                      "task_type": "local_bash", "is_backgrounded": True})
            send({"type": "assistant", "session_id": session, "message": {"id": "msg_%d" % n[0], "role": "assistant", "content": [{"type": "text", "text": text}]}})
            send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 50, "num_turns": 1, "result": text, "session_id": session,
                  "total_cost_usd": 0.01, "stop_reason": "end_turn", "usage": {"input_tokens": 300, "output_tokens": 60}})
            if background:
                time.sleep(0.3)
                send({"type": "system", "subtype": "task_notification", "task_id": "bg1", "tool_use_id": "toolu_bg1", "status": "completed",
                      "summary": "background check passed"})


if acp:
    run_acp()
else:
    run_claude()
