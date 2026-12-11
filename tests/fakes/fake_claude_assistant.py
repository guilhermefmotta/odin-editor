#!/usr/bin/env python3
"""A fake `claude` CLI for the Odin Assistant (src/assistant, docs/features.md). Nothing here talks to
a network or to the real Claude Code.

`claude -p --input-format stream-json --output-format stream-json ... --append-system-prompt <p>
--mcp-config <json>`: the stream-json protocol of the editor's sessions. Each user message is one
turn that calls Odin's MCP tools for real, through the server --mcp-config gives (`odin-editor --mcp`,
which reaches the running editor over its IPC channel), as Claude Code would:
  - a message about "apura" -> search_scope_set {"only": ["apuracao"]}
  - a message with "merge" and a branch ("feature/x") -> open_git {"view": "merge", "branch": ...}
  - "infra" -> search_scope_set {"exclude": ["infra"]}; "tudo" / "reset" -> search_scope_set {"reset": true}
  - "pipelines" -> open_view {"name": "pipelines"}
  - "projeto <name>" -> open_workspace {"name": <name>}
  - "git studio do <name>" / "git do repo <name>" -> open_git {"view": "studio", "repo": <name>}
then a one-line answer and the result. The tool_use / tool_result lines go to the chat as cards.
The init line (and the mcp_status control request) list the tools the server given by --mcp-config
REALLY has (its tools/list), as Claude Code does: the drawer's self-check reads them.
FAKE_CLAUDE_LOG (a file) gets the arguments (first line), every line the host sent, and the
"TOOLS <server> <names>" the server listed."""
import json, os, re, subprocess, sys

args = sys.argv[1:]
log_path = os.environ.get("FAKE_CLAUDE_LOG")
if log_path:
    with open(log_path, "a") as f:
        f.write("ARGS " + json.dumps(args) + "\n")


def arg(name):
    return args[args.index(name) + 1] if name in args and args.index(name) + 1 < len(args) else None


if "--input-format" not in args:
    sys.stdin.read()
    print("TITLE: Fake title\n\nA fake description.")
    sys.exit(0)

cwd = os.getcwd()
session = arg("--resume") or "fake-assistant-%d" % os.getpid()


def send(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def mcp_server():
    """the (first) server --mcp-config gives: its name and declaration"""
    config = arg("--mcp-config")
    if not config:
        return None, None
    try:
        servers = json.loads(config)["mcpServers"]
        name = next(iter(servers))
        return name, servers[name]
    except (ValueError, KeyError, StopIteration):
        return None, None


def mcp_exchange(request):
    """initialize + one request on the editor's MCP server given by --mcp-config, as Claude Code does"""
    name, server = mcp_server()
    if not server:
        return None
    env = dict(os.environ)
    env.update(server.get("env", {}))
    p = subprocess.Popen([server["command"]] + server.get("args", []), stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
    msgs = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "fake"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        dict(request, jsonrpc="2.0", id=2),
    ]
    out, _ = p.communicate(("\n".join(json.dumps(m) for m in msgs) + "\n").encode(), timeout=600)
    for line in out.decode().splitlines():
        try:
            m = json.loads(line)
        except ValueError:
            continue
        if m.get("id") == 2:
            return m.get("result") or {}
    return None


TOOLS = None


def server_tools():
    """the server's real tools/list (once): what the init line and mcp_status report"""
    global TOOLS
    if TOOLS is None:
        r = mcp_exchange({"method": "tools/list"})
        TOOLS = [t["name"] for t in (r or {}).get("tools", [])]
        if log_path:
            with open(log_path, "a") as f:
                f.write("TOOLS %s %s\n" % (mcp_server()[0], " ".join(TOOLS)))
    return TOOLS


def call_mcp(tool, arguments):
    name, server = mcp_server()
    if not server:
        return "no --mcp-config", True
    r = mcp_exchange({"method": "tools/call", "params": {"name": tool, "arguments": arguments}})
    if r is None:
        return "no answer", True
    return " ".join(c.get("text", "") for c in r.get("content", [])), bool(r.get("isError"))


def plan_team(low):
    """the team and the workflow: several tools in a row (reads first, as the prompt asks)"""
    if "prepara" in low and "workflow" in low:
        return [("workflow_set", {"stages": [{"name": "implement", "agents": ["fixo"]}, {"name": "review", "agents": ["revi"], "loop_with": "fixo", "max_rounds": 3},
                 {"name": "docs", "agents": ["doca"]}], "who_commits": "maestro"})], "Workflow preparado."
    if "time" in low and ("mostra" in low or "como" in low):
        return [("team_list", {}), ("workflow_get", {})], "Aqui está o time e o workflow."
    if "substitui" in low and "review" in low:
        m = re.search(r"modelo ([\w .-]+?)(?: n[oa] | na etapa|$)", low)
        model = m.group(1).strip() if m else "gemini low"
        return [("workflow_get", {}), ("workflow_set", {"ops": [{"op": "replace_agent", "stage": "review", "agent": "Revi", "engine": "agy", "model": model}]})], \
            "Pronto: a etapa de review agora roda no Antigravity."
    if "maestro" in low and "opus" in low:
        return [("teammate_set", {"id": "Maestro", "engine": "claude", "model": "Opus 5.5"})], "O Maestro agora roda no Opus 5.5."
    if "cria" in low and "teste" in low:
        return [("engines_list", {"engine": "codex"}), ("teammate_create", {"name": "Testa Codex", "role": "testes", "engine": "codex", "model": "astra",
                 "description": "Writes and runs the tests of a change; use it after code changes to cover them and report failures.",
                 "tools": ["Read", "Grep", "Glob", "Bash"]})], "Criei o Testa Codex."
    if "review dupla" in low:
        return [("workflow_set", {"ops": [
            {"op": "add_stage", "name": "review (Claude Fable)", "agents": ["revi"], "engine": "claude", "model": "fable"},
            {"op": "add_stage", "name": "review (Codex astra)", "agents": ["revi"], "engine": "codex", "model": "astra"}]})], "Adicionei as duas etapas de review."
    return None, None


def plan(prompt):
    low = prompt.lower()
    calls, answer = plan_team(low)
    if calls:
        return calls, None, answer
    m = re.search(r"git(?: studio)? do (?:repo )?([\w.-]+)", low)
    if m:
        return "open_git", {"view": "studio", "repo": m.group(1)}, "Abri o Git Studio do " + m.group(1) + "."
    m = re.search(r"projeto ([\w.-]+)", low)
    if m:
        return "open_workspace", {"name": m.group(1)}, "Abri o projeto " + m.group(1) + "."
    if "apura" in low:
        return "search_scope_set", {"only": ["apuracao"]}, "Pronto: a busca agora olha só as pastas da apuração."
    if "merge" in low:
        m = re.search(r"(feature/[\w.-]+|[\w.-]+/[\w.-]+)", prompt)
        return "open_git", {"view": "merge", "branch": m.group(1) if m else "main"}, "Abri o merge da branch no repositório certo."
    if "infra" in low:
        return "search_scope_set", {"exclude": ["infra"]}, "Tirei as pastas de infra da busca."
    if "tudo" in low or "reset" in low:
        return "search_scope_set", {"reset": True}, "A busca voltou a olhar todas as pastas."
    if "pipeline" in low:
        return "open_view", {"name": "pipelines"}, "Abri os pipelines."
    return None, None, "Posso filtrar a busca, abrir views do Odin e o git. O que você quer fazer?"


n = 0


def turn(prompt):
    global n
    n += 1
    server = mcp_server()[0] or "odin"
    send({"type": "system", "subtype": "init", "session_id": session, "cwd": cwd, "model": "claude-opus-5-5", "permissionMode": "default",
          "tools": ["Read"] + ["mcp__%s__%s" % (server, t) for t in server_tools()], "mcp_servers": [{"name": server, "status": "connected"}]})
    tool, arguments, answer = plan(prompt)
    calls = tool if isinstance(tool, list) else ([(tool, arguments)] if tool else [])
    for k, (tool, arguments) in enumerate(calls):
        use_id = "toolu_as_%d_%d" % (n, k)
        send({"type": "assistant", "session_id": session, "message": {"id": "msg_use_%d_%d" % (n, k), "role": "assistant", "model": "claude-opus-5-5",
              "content": [{"type": "tool_use", "id": use_id, "name": "mcp__%s__%s" % (server, tool), "input": arguments}]}})
        text, error = call_mcp(tool, arguments)
        if log_path:
            with open(log_path, "a") as f:
                f.write("RESULT %s %s %s\n" % (tool, "ERROR" if error else "OK", json.dumps(text)))
        send({"type": "user", "session_id": session, "message": {"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": use_id, "content": [{"type": "text", "text": text}], "is_error": error}]}})
        if error:
            answer = "Não deu: " + text
            break
    send({"type": "assistant", "session_id": session, "message": {"id": "msg_answer_%d" % n, "role": "assistant", "model": "claude-opus-5-5",
          "content": [{"type": "text", "text": answer}]}})
    send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 900, "num_turns": 1, "result": answer, "session_id": session,
          "total_cost_usd": 0.01, "usage": {"input_tokens": 10, "output_tokens": 20}})


while True:
    line = sys.stdin.readline()
    if not line:
        sys.exit(0)
    if log_path:
        with open(log_path, "a") as f:
            f.write(line)
    line = line.strip()
    if not line:
        continue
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
        elif sub == "mcp_status":
            name = mcp_server()[0]
            body = {"mcpServers": [{"name": name, "status": "connected", "tools": [{"name": t} for t in server_tools()]}] if name else []}
        send({"type": "control_response", "response": {"subtype": "success", "request_id": msg.get("request_id"), "response": body}})
    elif kind == "user":
        content = msg.get("message", {}).get("content")
        prompt = " ".join(c.get("text", "") for c in content if isinstance(c, dict)) if isinstance(content, list) else str(content)
        turn(prompt)
