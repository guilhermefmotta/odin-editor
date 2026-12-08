#!/usr/bin/env python3
"""A fake `claude` CLI for the slash commands and the MCP servers of a session (engine/slash_commands,
the Connectors tab, the chat's "needs sign-in" notice). Nothing here talks to a network, opens a
browser or touches the real Claude Code: the shapes are the ones `claude -p` 2.1.337 answers with.

- `claude -p --input-format stream-json --output-format stream-json ...`: the handshake
  (initialize: commands, models), then the control requests of the editor:
    mcp_status        {mcpServers: [{name, status, error, transport, scope, tools}]}
    mcp_authenticate  {authUrl, requiresUserAction, callbackExpected, redirectScheme, callbackPort};
                      the "browser" finishes FAKE_AUTH_DELAY seconds later (default 2): connected
    mcp_reconnect     connected when $HOME/.fake-mcp-token-<server> exists (a terminal sign-in),
                      else an error for a failed server
    mcp_toggle        disabled / connected
    get_context_usage, get_session_cost, claude_authenticate, claude_oauth_wait_for_completion
  Each user message: the init line (mcp_servers with their status, the tools, slash_commands), an
  answer, the result. "/compact" and "/context" answer as the CLI does headless.
- `claude mcp login <server>`: writes $HOME/.fake-mcp-token-<server> (the token another process
  stores); `claude auth login`: prints that it signed in.
FAKE_CLAUDE_LOG (a file) gets every line the host sent."""
import json, os, sys, threading, time

args = sys.argv[1:]
home = os.environ.get("HOME", "/tmp")


def token_file(server):
    return os.path.join(home, ".fake-mcp-token-" + server.replace(":", "_").replace("/", "_"))


if args[:2] == ["mcp", "login"] and len(args) > 2:
    open(token_file(args[2]), "w").write("token")
    print("Authenticated with %s (fake)." % args[2])
    sys.exit(0)
if args[:2] == ["auth", "login"]:
    print("Signed in (fake).")
    sys.exit(0)
if "--input-format" not in args:
    sys.stdin.read()
    print("TITLE: Fake title\n\nA fake description.")
    sys.exit(0)

log_path = os.environ.get("FAKE_CLAUDE_LOG")
lock = threading.Lock()
session = "fake-mcp-%d" % os.getpid()
delay = float(os.environ.get("FAKE_AUTH_DELAY", "2"))

servers = {
    "plugin:sentry:sentry": {"status": "needs-auth", "transport": "http", "scope": "dynamic", "tools": []},
    "github": {"status": "connected", "transport": "http", "scope": "user",
               "tools": ["create_issue", "list_pull_requests", "get_file_contents", "search_code"]},
    "postgres": {"status": "failed", "transport": "stdio", "scope": "project",
                 "error": "MCP error -32000: Connection closed", "tools": []},
    "linear": {"status": "disabled", "transport": "sse", "scope": "user", "tools": []},
}
if os.environ.get("FAKE_MCP_ALL_CONNECTED"):
    servers["plugin:sentry:sentry"]["status"] = "connected"
    servers["plugin:sentry:sentry"]["tools"] = ["search_issues", "get_issue_details"]

commands = [
    {"name": "compact", "description": "Free up context by summarizing the conversation so far",
     "argumentHint": "<optional custom summarization instructions>", "builtin": True},
    {"name": "context", "description": "Show current context usage", "argumentHint": "", "builtin": True},
    {"name": "mcp", "description": "Manage MCP servers", "argumentHint": "[reconnect|enable|disable [<server>|all]]", "builtin": True},
    {"name": "model", "description": "Set the AI model for Claude Code", "argumentHint": "<model>", "builtin": True},
    {"name": "config", "description": "Set a setting by key", "argumentHint": "key=value", "builtin": True},
    {"name": "clear", "description": "Start a new session with empty context", "argumentHint": "[name]", "builtin": True},
    {"name": "agents", "description": "(removed) Ask Claude to create/manage subagents", "argumentHint": "", "builtin": True},
    {"name": "usage", "description": "Show session cost, plan usage", "argumentHint": "", "builtin": True, "aliases": ["cost", "stats"]},
    {"name": "init", "description": "Initialize a new CLAUDE.md file with codebase documentation", "argumentHint": "", "builtin": True},
    {"name": "review-pr", "description": "Review a pull request (project skill)", "argumentHint": "<pr>"},
    {"name": "sentry:seer", "description": "Ask Seer about a Sentry issue (plugin)", "argumentHint": "<issue>", "plugin": "sentry"},
    {"name": "__remote-workflow", "description": "internal", "argumentHint": "", "builtin": True},
]


def emit(obj):
    with lock:
        sys.stdout.write(json.dumps(obj) + "\n")
        sys.stdout.flush()


def ok(rid, response=None):
    body = {"subtype": "success", "request_id": rid}
    if response is not None:
        body["response"] = response
    emit({"type": "control_response", "response": body})


def err(rid, message):
    emit({"type": "control_response", "response": {"subtype": "error", "request_id": rid, "error": message}})


def status_rows():
    rows = []
    for name, s in servers.items():
        row = {"name": name, "status": s["status"], "transport": s["transport"], "scope": s["scope"],
               "config": {"type": s["transport"]}}
        if s.get("error") and s["status"] == "failed":
            row["error"] = s["error"]
        if s["status"] == "connected":
            row["serverInfo"] = {"name": name, "version": "1.0.0"}
            row["tools"] = [{"name": t} for t in s["tools"]]
        rows.append(row)
    return rows


def init_line():
    tools = ["Bash", "Edit", "Read"]
    for name, s in servers.items():
        if s["status"] == "connected":
            prefix = "".join(c if c.isalnum() or c in "_-" else "_" for c in name)
            tools += ["mcp__%s__%s" % (prefix, t) for t in s["tools"]]
    return {"type": "system", "subtype": "init", "session_id": session, "cwd": os.getcwd(), "model": "claude-opus-5-5",
            "permissionMode": "default", "tools": tools,
            "mcp_servers": [{"name": n, "status": s["status"]} for n, s in servers.items()],
            "slash_commands": [c["name"] for c in commands], "terminal_slash_commands": ["doctor"]}


def answer(text):
    emit({"type": "assistant", "message": {"id": "msg-%d" % time.time_ns(), "role": "assistant", "model": "claude-opus-5-5",
                                           "content": [{"type": "text", "text": text}]}, "session_id": session})
    emit({"type": "result", "subtype": "success", "is_error": False, "result": text, "session_id": session,
          "total_cost_usd": 0.0123, "duration_ms": 900, "num_turns": 1,
          "usage": {"input_tokens": 1200, "output_tokens": 80}})


def finish_auth(name):
    time.sleep(delay)
    servers[name]["status"] = "connected"
    servers[name]["tools"] = ["search_issues", "get_issue_details"]


for raw in sys.stdin:
    raw = raw.strip()
    if not raw:
        continue
    if log_path:
        with open(log_path, "a") as f:
            f.write(raw + "\n")
    try:
        msg = json.loads(raw)
    except ValueError:
        continue
    if msg.get("type") == "control_request":
        rid = msg.get("request_id")
        req = msg.get("request", {})
        sub = req.get("subtype")
        name = req.get("serverName", "")
        if sub == "initialize":
            ok(rid, {"commands": commands, "agents": [], "current_permission_mode": "default",
                     "models": [{"value": "opus", "displayName": "Opus 5.5", "resolvedModel": "claude-opus-5-5"},
                                {"value": "sonnet", "displayName": "Sonnet 5.5", "resolvedModel": "claude-sonnet-5-5"}]})
        elif sub == "mcp_status":
            ok(rid, {"mcpServers": status_rows()})
        elif sub == "mcp_authenticate":
            if name not in servers:
                err(rid, "Server not found: " + name)
            elif servers[name]["transport"] == "stdio":
                err(rid, 'Server type "stdio" does not support OAuth authentication')
            else:
                ok(rid, {"authUrl": "http://127.0.0.1:47123/fake-oauth/authorize?server=" + name, "requiresUserAction": True,
                         "callbackExpected": True, "redirectScheme": "localhost", "callbackPort": 47123, "state": "fake-state"})
                threading.Thread(target=finish_auth, args=(name,), daemon=True).start()
        elif sub == "mcp_reconnect":
            if name not in servers:
                err(rid, "Server not found: " + name)
            elif servers[name]["status"] == "needs-auth" and os.path.exists(token_file(name)):
                servers[name]["status"] = "connected"
                servers[name]["tools"] = ["search_issues", "get_issue_details"]
                ok(rid)
            elif servers[name]["status"] == "failed":
                err(rid, servers[name].get("error", "Connection failed"))
            else:
                ok(rid)
        elif sub == "mcp_toggle":
            if name not in servers:
                err(rid, "Server not found: " + name)
            else:
                servers[name]["status"] = "connected" if req.get("enabled") else "disabled"
                ok(rid)
        elif sub == "get_context_usage":
            ok(rid, {"model": "claude-opus-5-5", "totalTokens": 14151, "maxTokens": 1000000, "percentage": 1,
                     "categories": [{"name": "System prompt", "tokens": 1841}, {"name": "System tools", "tokens": 10106},
                                    {"name": "MCP tools", "tokens": 2072}, {"name": "Messages", "tokens": 132}]})
        elif sub == "get_session_cost":
            ok(rid, {"text": "Total cost:            $0.0123\nTotal duration (API):  0.9s\nUsage:                 1.2k input, 80 output"})
        elif sub == "claude_authenticate":
            ok(rid, {"manualUrl": "http://127.0.0.1:47124/fake-login/manual", "automaticUrl": "http://127.0.0.1:47124/fake-login/auto"})
        elif sub == "claude_oauth_wait_for_completion":
            time.sleep(min(delay, 1.0))
            ok(rid, {"account": {"email": "fake@example.com"}})
        else:
            ok(rid)
        continue
    if msg.get("type") == "user":
        content = msg.get("message", {}).get("content")
        text = content if isinstance(content, str) else " ".join(
            b.get("text", "") for b in (content or []) if isinstance(b, dict) and b.get("type") == "text")
        emit(init_line())
        if text.startswith("/compact"):
            answer("Compacted the conversation (fake).")
        elif text.startswith("/context"):
            answer("## Context Usage\n\n**Tokens:** 14.1k / 1m (1%)")
        elif text.startswith("/"):
            answer("Unknown skill: " + text.split()[0][1:])
        else:
            answer("Done (fake): " + text[:60])
