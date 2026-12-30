#!/usr/bin/env python3
"""A scripted ACP agent in the shape of the Codex adapter (codex-acp) for the editor's tests.

The handshake offers Codex-like modes (read-only / auto / full-access) and models as a session
config option; one turn has reasoning, a plan, a command (a terminal-like execute call), an
edit of notes.txt in the session's folder asked first through session/request_permission, a
usage_update with the session's cost, and an answer. `FAKE_ACP_LOG` (a file) gets what the
client sent. In a prompt, after what Odin tells before it: "wait:<s>" pauses, "quiet" answers with
no command nor edit, "limited" hits a usage limit once, "say:<words+joined+by+plus>" is the answer. `FAKE_ACP_NOLOAD`: session/load fails.
A prompt with "mcp:<tool>[:k=v;k=v]" is a turn that calls that tool of the `odin` server given in
session/new's mcpServers instead (its answer: the turn's text, and a line of $FAKE_CLAUDE_MCP_LOG).
Runs with any python 3 (Unix and Windows); nothing here talks to a network."""
import json, os, subprocess, sys, time

log_path = os.environ.get("FAKE_ACP_LOG")
cwd = os.getcwd()
session = "fake-codex-1"
next_id = [5000]
limited = []
mcp_servers = []


def send(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def log(obj):
    if log_path:
        with open(log_path, "a") as f:
            f.write(json.dumps(obj) + "\n")


def update(u):
    send({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": session, "update": u}})


def read():
    line = sys.stdin.readline()
    if not line:
        sys.exit(0)
    msg = json.loads(line)
    log(msg)
    return msg


def wait_response(rid):
    while True:
        msg = read()
        if msg.get("id") == rid and "method" not in msg:
            return msg


def call_mcp(tool, arguments):
    server = next((s for s in mcp_servers if s.get("name") == "odin"), None)
    if not server:
        return "no odin server in session/new"
    env = dict(os.environ)
    env.update({e["name"]: e["value"] for e in server.get("env") or []})
    msgs = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "fake"}}},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": tool, "arguments": arguments}}]
    p = subprocess.run([server["command"]] + server.get("args", []), input=("\n".join(json.dumps(m) for m in msgs) + "\n").encode(),
                       stdout=subprocess.PIPE, env=env, timeout=60)
    for line in p.stdout.decode().splitlines():
        m = json.loads(line)
        if m.get("id") == 2:
            r = m.get("result") or {}
            return ("error: " if r.get("isError") else "") + " ".join(c.get("text", "") for c in r.get("content", []))
    return "no answer"


def mcp_turn(pid, words):
    answers = []
    for word in words:
        tool, _, rest = word[4:].partition(":")
        answers.append(call_mcp(tool, dict(kv.split("=", 1) for kv in rest.split(";") if "=" in kv)))
        if os.environ.get("FAKE_CLAUDE_MCP_LOG"):
            with open(os.environ["FAKE_CLAUDE_MCP_LOG"], "a") as f:
                f.write(json.dumps({"tool": tool, "session": session, "engine": "codex", "answer": answers[-1]}) + "\n")
    update({"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "\n".join(answers)}})
    send({"jsonrpc": "2.0", "id": pid, "result": {"stopReason": "end_turn"}})


def turn(pid, prompt=""):
    for end in ("</odin_handoff>", "</odin-context>"):
        if end in prompt:
            prompt = prompt.rsplit(end, 1)[1]
    words = prompt.split()
    answer_text = "Added a second line to `notes.txt`."
    for w in words:
        if w.startswith("say:"):
            answer_text = w[4:].replace("+", " ")
        if w.startswith("wait:"):
            time.sleep(float(w[5:] or "1"))
    if "limited" in words and not limited:  # once: the usage limit stops the turn
        limited.append(1)
        send({"jsonrpc": "2.0", "id": pid, "error": {"code": -32000, "message": "rate limit exceeded, try again in 2h 15m"}})
        return
    if "quiet" in words:
        update({"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": answer_text}})
        send({"jsonrpc": "2.0", "id": pid, "result": {"stopReason": "end_turn", "usage": {"inputTokens": 900, "outputTokens": 120}}})
        return
    update({"sessionUpdate": "agent_thought_chunk", "content": {"type": "text", "text": "**Planning** the change to notes.txt"}})
    update({"sessionUpdate": "plan", "entries": [
        {"content": "Inspect the folder", "priority": "medium", "status": "completed"},
        {"content": "Update notes.txt", "priority": "high", "status": "in_progress"}]})
    update({"sessionUpdate": "tool_call", "toolCallId": "call_ls", "title": "ls", "kind": "execute", "status": "in_progress",
            "rawInput": {"command": ["bash", "-lc", "ls"], "cwd": cwd}})
    update({"sessionUpdate": "tool_call_update", "toolCallId": "call_ls", "status": "completed",
            "content": [{"type": "content", "content": {"type": "text", "text": "notes.txt\n"}}]})
    path = os.path.join(cwd, "notes.txt")
    old = open(path).read() if os.path.exists(path) else None
    new = (old or "") + "second line\n"
    update({"sessionUpdate": "tool_call", "toolCallId": "call_edit", "title": "Edit notes.txt", "kind": "edit", "status": "pending",
            "locations": [{"path": path}], "content": [{"type": "diff", "path": path, "oldText": old, "newText": new}]})
    next_id[0] += 1
    rid = next_id[0]
    send({"jsonrpc": "2.0", "id": rid, "method": "session/request_permission", "params": {"sessionId": session,
          "toolCall": {"toolCallId": "call_edit", "title": "Edit notes.txt"},
          "options": [{"optionId": "approved", "name": "Yes", "kind": "allow_once"},
                      {"optionId": "approved-for-session", "name": "Always", "kind": "allow_always"},
                      {"optionId": "abort", "name": "No, and tell Codex what to do differently", "kind": "reject_once"}]}})
    answer = wait_response(rid)
    outcome = answer.get("result", {}).get("outcome", {})
    if outcome.get("optionId") in ("approved", "approved-for-session"):
        with open(path, "w", newline="\n") as f:
            f.write(new)
        update({"sessionUpdate": "tool_call_update", "toolCallId": "call_edit", "status": "completed",
                "content": [{"type": "diff", "path": path, "oldText": old, "newText": new}]})
    else:
        update({"sessionUpdate": "tool_call_update", "toolCallId": "call_edit", "status": "failed"})
    update({"sessionUpdate": "usage_update", "used": 12000, "size": 272000, "cost": {"amount": 0.0125, "currency": "USD"}})
    update({"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": answer_text}})
    send({"jsonrpc": "2.0", "id": pid, "result": {"stopReason": "end_turn", "usage": {"inputTokens": 900, "outputTokens": 120}}})


while True:
    msg = read()
    method = msg.get("method")
    mid = msg.get("id")
    if method == "initialize":
        send({"jsonrpc": "2.0", "id": mid, "result": {"protocolVersion": 1,
              "agentInfo": {"name": "fake-codex-acp", "title": "Fake Codex", "version": "0"},
              "agentCapabilities": {"loadSession": True, "promptCapabilities": {"image": True, "embeddedContext": True},
                                    "mcpCapabilities": {"http": True}},
              "authMethods": [{"id": "openai-api-key", "name": "Use OPENAI_API_KEY"}]}})
    elif method in ("session/new", "session/load"):
        if method == "session/load" and os.environ.get("FAKE_ACP_NOLOAD"):
            send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32000, "message": "no such session"}})
            continue
        if method == "session/load":
            session = msg["params"]["sessionId"]
        mcp_servers = msg["params"].get("mcpServers") or []
        send({"jsonrpc": "2.0", "id": mid, "result": {"sessionId": session,
              "modes": {"currentModeId": "auto", "availableModes": [
                  {"id": "read-only", "name": "Read Only"}, {"id": "auto", "name": "Auto"}, {"id": "full-access", "name": "Full Access"}]},
              "configOptions": [{"id": "model", "category": "model", "type": "select", "currentValue": "fake-model-a",
                                 "options": [{"value": "fake-model-a", "name": "Fake Model A"}, {"value": "fake-model-b", "name": "Fake Model B"}]}]}})
    elif method == "session/prompt":
        # (the message itself: an "mcp:" in the conversation Odin tells it was somebody else's)
        said = "\n".join(b.get("text", "") for b in msg["params"].get("prompt", []))
        for end in ("</odin_handoff>", "</odin-context>"):
            said = said.rsplit(end, 1)[-1]
        words = [w for w in said.split() if w.startswith("mcp:")]
        if words:
            mcp_turn(mid, words)
        else:
            turn(mid, "\n".join(c.get("text", "") for c in msg["params"].get("prompt", []) if isinstance(c, dict)))
    elif method in ("session/set_mode", "session/set_config_option", "session/set_model"):
        if method == "session/set_mode":
            update({"sessionUpdate": "current_mode_update", "currentModeId": msg["params"]["modeId"]})
        send({"jsonrpc": "2.0", "id": mid, "result": {}})
    elif method == "session/cancel":
        pass
    elif mid is not None:
        send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": "unknown " + str(method)}})
