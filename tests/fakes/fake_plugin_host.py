#!/usr/bin/env python3
"""A stand-in for odin-plugin-host (docs/plans/plugins.md G3) in the AI-plugin tests (P4): it speaks the host
protocol on stdin / stdout (line-delimited JSON-RPC 2.0) and plays what sdk/samples/jira-lite/main.lua does:

  plugin.load            -> registers its tool `lookup` (ai.tools.register), answers ok
  ai.tool.call           -> answers from the same canned issues as main.lua (ODN-1 ... ODN-3)
  event activity_changed -> asks ai.activity; with $FAKE_PLUGIN_HOST_SEND (a JSON object, "$SESSION" replaced by
                            the first session of the activity that is not busy) sends it once with ai.send
                            (again on the next event while the editor refuses it: a busy session)
  plugin.unload          -> ok

$FAKE_PLUGIN_HOST_EXTRA: a JSON list of [method, params] requests sent after a load (each with the plugin's id).
$FAKE_PLUGIN_HOST_LOG (a file) gets every message in and out, one JSON line each ({"in": ...} / {"out": ...}),
and what it did ({"did": ...})."""
import json
import os
import sys

LOG = os.environ.get("FAKE_PLUGIN_HOST_LOG")
ISSUES = {
    "ODN-1": ("Login button does nothing on Safari", "In Progress", "ana", "bug"),
    "ODN-2": ("Export the activity as CSV", "To Do", "rui", "feature"),
    "ODN-3": ("Upgrade the CI runners", "Done", "lia", "chore"),
}


def log(obj):
    if LOG:
        with open(LOG, "a") as f:
            f.write(json.dumps(obj) + "\n")


def write(obj):
    log({"out": obj})
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


next_id = [0]
waiting = {}  # our request id -> callback(response)


def request(method, params, callback=None):
    next_id[0] += 1
    rid = "h%d" % next_id[0]
    waiting[rid] = callback or (lambda r: None)
    write({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})


def describe(key):
    s, status, who, kind = ISSUES[key]
    return "%s: %s (%s, %s, assignee %s)" % (key, s, kind, status, who)


def lookup(args):
    key = (args.get("key") or "").upper()
    if not key:
        return {"text": "\n".join(sorted(describe(k) for k in ISSUES if ISSUES[k][1] != "Done"))}
    if key not in ISSUES:
        return {"text": "No issue " + key, "isError": True}
    return {"text": describe(key)}


plugins = []
sent = [False]
sending = [False]


def on_activity(plugin, response):
    result = response.get("result") or {}
    items = result.get("items") or []
    log({"did": "activity", "items": len(items), "error": response.get("error")})
    template = os.environ.get("FAKE_PLUGIN_HOST_SEND")
    if not template or sent[0] or sending[0]:
        return
    target = None
    for it in items:
        if it.get("session") and it.get("state") not in ("working", "needs-you", "queued"):
            target = it["session"]
            break
    if "$SESSION" in template and not target:
        return
    params = json.loads(template.replace("$SESSION", target or ""))
    params["plugin"] = plugin
    sending[0] = True

    def done(r):
        sending[0] = False
        if "result" in r:
            sent[0] = True
        log({"did": "send", "response": r})

    request("ai.send", params, done)


for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    try:
        msg = json.loads(line)
    except ValueError:
        continue
    log({"in": msg})
    method = msg.get("method")
    if method is None:  # a response to one of ours
        cb = waiting.pop(msg.get("id"), None)
        if cb:
            cb(msg)
        continue
    params = msg.get("params") or {}
    rid = msg.get("id")
    if method == "plugin.load":
        pid = params.get("id")
        plugins.append(pid)
        write({"jsonrpc": "2.0", "id": rid, "result": {"loaded": pid}})
        request("ai.tools.register", {"plugin": pid, "name": "lookup", "title": "Look up an issue",
                                      "description": "An issue of the team's tracker by its key (ODN-1): summary, kind, status and assignee.",
                                      "input_schema": {"type": "object", "properties": {"key": {"type": "string", "description": "The issue key"}}},
                                      "read_only": True},
                lambda r: log({"did": "register", "response": r}))
        for m, p in json.loads(os.environ.get("FAKE_PLUGIN_HOST_EXTRA") or "[]"):
            p = dict(p)
            p["plugin"] = pid
            request(m, p, lambda r, m=m: log({"did": m, "response": r}))
    elif method == "plugin.unload":
        if params.get("id") in plugins:
            plugins.remove(params.get("id"))
        write({"jsonrpc": "2.0", "id": rid, "result": {}})
    elif method == "ai.tool.call":
        log({"did": "tool", "tool": params.get("tool"), "args": params.get("args"), "caller": params.get("caller")})
        if params.get("tool") == "lookup":
            write({"jsonrpc": "2.0", "id": rid, "result": lookup(params.get("args") or {})})
        else:
            write({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "no tool " + str(params.get("tool"))}})
    elif method == "event":
        if params.get("kind") == "activity_changed" and params.get("id") in plugins:
            pid = params["id"]
            request("ai.activity", {"plugin": pid}, lambda r, pid=pid: on_activity(pid, r))
    elif rid is not None:
        write({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "unknown method " + method}})
