#!/usr/bin/env python3
"""A scripted ACP agent in the shape of the Codex adapter (codex-acp) for the editor's tests.

The handshake offers Codex-like modes (read-only / auto / full-access) and models as a session
config option; one turn has reasoning, a plan, a command (a terminal-like execute call), an
edit of notes.txt in the session's folder asked first through session/request_permission, a
usage_update with the session's cost, and an answer. `FAKE_ACP_LOG` (a file) gets what the
client sent. Runs with any python 3 (Unix and Windows); nothing here talks to a network."""
import json, os, sys

log_path = os.environ.get("FAKE_ACP_LOG")
cwd = os.getcwd()
session = "fake-codex-1"
next_id = [5000]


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


def turn(pid):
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
    update({"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "Added a second line to `notes.txt`."}})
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
        if method == "session/load":
            session = msg["params"]["sessionId"]
        send({"jsonrpc": "2.0", "id": mid, "result": {"sessionId": session,
              "modes": {"currentModeId": "auto", "availableModes": [
                  {"id": "read-only", "name": "Read Only"}, {"id": "auto", "name": "Auto"}, {"id": "full-access", "name": "Full Access"}]},
              "configOptions": [{"id": "model", "category": "model", "type": "select", "currentValue": "fake-model-a",
                                 "options": [{"value": "fake-model-a", "name": "Fake Model A"}, {"value": "fake-model-b", "name": "Fake Model B"}]}]}})
    elif method == "session/prompt":
        turn(mid)
    elif method in ("session/set_mode", "session/set_config_option", "session/set_model"):
        if method == "session/set_mode":
            update({"sessionUpdate": "current_mode_update", "currentModeId": msg["params"]["modeId"]})
        send({"jsonrpc": "2.0", "id": mid, "result": {}})
    elif method == "session/cancel":
        pass
    elif mid is not None:
        send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": "unknown " + str(method)}})
