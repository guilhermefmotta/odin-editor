#!/usr/bin/env python3
"""A fake `claude` CLI for the remote-development tests (docs/remote.md, phase 2). Nothing here
talks to a network or to the real Claude Code.

- `claude -p --input-format stream-json --output-format stream-json ...`: the stream-json
  protocol of the editor's sessions. The initialize control request gets its models; each user
  message is one turn: the system init, an Edit of README.md in the session's folder (written to
  the transcript under $HOME/.claude/projects/<slug>/<session>.jsonl, as Claude Code does), a call
  of the editor's MCP tool mark_for_review through the server given by --mcp-config (the remote's
  `odin-editor --mcp`, reaching the editor through the remote server's bridge), the answer, the
  result. A prompt with "permission" first asks the host to allow a Bash command (can_use_tool).
  Its answers carry usage (cache read / creation) and the result modelUsage's contextWindow (200k);
  "edit:<path>" edits that file instead of README.md; "bashwrite:<a>+<b>" runs a Bash call that appends
  to those files; "openfile" calls the editor's open_file on the edited file.
  "multiedit:<a>+<b>" Edits each of those files (its 2nd line changed, a line added at the end; made
  when missing: a Write that creates it), "rmcmd:<a>+<b>" a Bash call that deletes them (the review tests),
  "lineedit:<a>@<n>" an Edit of line n of that file alone (workspaces sharing a file); "wait:<s>" pauses
  first, "linger:<s>" after the edits (Stop ends it); the host's PreToolUse hooks (initialize's "hooks": Odin's file claims) are
  asked before each multiedit write, their answer awaited ($FAKE_CLAUDE_HOOK_LOG gets each decision); "mcp:<tool>:k=v;k=v" calls the editor's MCP tool (answer appended to $FAKE_CLAUDE_MCP_LOG), "mcplist" logs its tools/list names there.
  "stale:<a>@<n>" writes that file whole from the copy it read at the turn's start (after "wait:"), line n changed;
  a prompt starting "[Odin conflict resolver]" merges the conflict it describes ($FAKE_CLAUDE_RESOLVE=markers|drop|nothing: fails;
  =once: markers left unless told its previous attempt was not accepted (a retry); =twice: markers left unless another
  bot's attempts were not accepted (the fallback bot); $FAKE_CLAUDE_RESOLVE_WAIT=<s>: a pause first, the file read after it;
  $FAKE_CLAUDE_RESOLVE_LINGER=<s>: a pause after the write, before its turn ends).
  "big" / "huge" in a prompt fill the context to 85% / 92% ("overflow": 214k, past the 200k it reports), and read README.md (~9k tokens),
  run a command that fails, read README.md again; "/compact" answers with a compact_boundary.
- `claude plugin ...`: recorded in $HOME/.fake-claude-plugin.log ("marketplace list" names the
  marketplaces added).
- `claude -p` with a prompt on stdin (drafts): a fixed answer.
"makeplan": the planner of Plan Review (see planner_mode). A bot's handoff (it asks for a `STATUS: <word>` line):
the answer ends with "STATUS: READY".
FAKE_CLAUDE_LOG (a file) gets every line the host sent; FAKE_CLAUDE_ARGV_LOG every start's argv and cwd."""
import json, os, socket, subprocess, sys, time

args = sys.argv[1:]
home = os.environ.get("HOME", "/tmp")

# FAKE_CLAUDE_ARGV_LOG (a file): every start's arguments and folder, one JSON line each (the tests of
# a workspace of several folders read its --add-dir there)
if os.environ.get("FAKE_CLAUDE_ARGV_LOG"):
    with open(os.environ["FAKE_CLAUDE_ARGV_LOG"], "a") as f:
        f.write(json.dumps({"cwd": os.getcwd(), "argv": args}) + "\n")


def arg(name):
    return args[args.index(name) + 1] if name in args and args.index(name) + 1 < len(args) else None


if args and args[0] == "plugin":
    log = os.path.join(home, ".fake-claude-plugin.log")
    with open(log, "a") as f:
        f.write(" ".join(args) + "\n")
    if args[1:3] == ["marketplace", "list"]:
        try:
            for line in open(log):
                if line.startswith("plugin marketplace add"):
                    print("custom-editor-local (" + line.split()[-1] + ")")
        except OSError:
            pass
    sys.exit(0)

if "--input-format" not in args:
    prompt = sys.stdin.read()
    if "This is a TEST RUN of a bot" in prompt:  # a bot's test run (the Team's Test run): a review of the sample
        skills = [l[len("## Skill: "):].strip() for l in prompt.splitlines() if l.startswith("## Skill: ")]
        print("Claude review (fake, model %s).\nSkills loaded: %s.\nFindings: none.\nSTATUS: APPROVED"
              % (arg("--model") or "default", ", ".join(skills) if skills else "none"))
        sys.exit(0)
    print("TITLE: Fake title\n\nA fake description.")
    sys.exit(0)

cwd = os.getcwd()
session = arg("--resume") or "fake-remote-%d" % os.getpid()
slug = "".join(c if c.isalnum() else "-" for c in cwd)
transcript_dir = os.path.join(home, ".claude", "projects", slug)
os.makedirs(transcript_dir, exist_ok=True)
transcript = os.path.join(transcript_dir, session + ".jsonl")
log_path = os.environ.get("FAKE_CLAUDE_LOG")
sys.stderr.write("fake claude: started in %s\n" % cwd)
sys.stderr.flush()


def num(text):
    """the number a word starts with ("14\").": 14, a word quoted in a bot's context), 0 when none"""
    import re
    m = re.match(r"[0-9]*\.?[0-9]+", text)
    return float(m.group(0)) if m else 0.0


def send(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def keep(obj):
    obj = dict(obj, sessionId=session, cwd=cwd)
    with open(transcript, "a") as f:
        f.write(json.dumps(obj) + "\n")


def now():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def call_mcp(tool, arguments):
    """initialize + tools/call on the editor's MCP server given by --mcp-config, as Claude Code does"""
    return mcp_exchange({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": tool, "arguments": arguments}})


def list_mcp_tools():
    """initialize + tools/list: the names of the tools the editor's MCP server offers (its plugins' too)"""
    return mcp_exchange({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})


def mcp_exchange(second):
    # FAKE_CLAUDE_MCP_CONFIG: the server when the editor gives none (its plugin is not installed in a test HOME)
    config = arg("--mcp-config") or os.environ.get("FAKE_CLAUDE_MCP_CONFIG")
    if not config:
        return "no --mcp-config"
    try:
        servers = json.loads(config)["mcpServers"]
        server = servers["odin"] if "odin" in servers else servers["custom-editor"]
    except (ValueError, KeyError):
        return "bad --mcp-config"
    env = dict(os.environ)
    env.update(server.get("env") or {})
    p = subprocess.Popen([server["command"]] + server.get("args", []), stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
    msgs = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "fake"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        second,
    ]
    out, _ = p.communicate(("\n".join(json.dumps(m) for m in msgs) + "\n").encode(), timeout=60)
    for line in out.decode().splitlines():
        try:
            m = json.loads(line)
        except ValueError:
            continue
        if m.get("id") == 2:
            r = m.get("result") or {}
            if second["method"] == "tools/list":
                return " ".join(t.get("name", "") for t in r.get("tools", []))
            text = " ".join(c.get("text", "") for c in r.get("content", []))
            return ("error: " if r.get("isError") else "") + text
    return "no answer"


pending = []  # lines read while waiting for a control_response
hooks = []    # the host's PreToolUse hooks (initialize's "hooks"): [(matcher, callback id)]


def read_line():
    if pending:
        return pending.pop(0)
    line = sys.stdin.readline()
    if not line:
        sys.exit(0)
    if log_path:
        with open(log_path, "a") as f:
            f.write(line)
    return line


def linger(seconds):
    """a pause the host's interrupt (Stop) ends, the turn with it: True then"""
    end = time.time() + seconds
    if os.name == "nt":
        time.sleep(seconds)
        return False
    import select
    while time.time() < end:
        if not select.select([sys.stdin], [], [], 0.2)[0]:
            continue
        line = read_fresh()
        if '"interrupt"' not in line:
            pending.append(line)
            continue
        send({"type": "control_response", "response": {"subtype": "success", "request_id": json.loads(line).get("request_id", "")}})
        send({"type": "result", "subtype": "error_during_execution", "is_error": True, "duration_ms": 500, "num_turns": 1, "session_id": session})
        return True
    return False


def read_fresh():
    """the next line from the host itself (not one put aside: waiting for an answer, the others wait in `pending`)"""
    line = sys.stdin.readline()
    if not line:
        sys.exit(0)
    if log_path:
        with open(log_path, "a") as f:
            f.write(line)
    return line


def pre_tool_use(name, tool_input, tid):
    """Claude Code's PreToolUse hook callbacks the host registered (Odin's file claims): asked before the tool
    runs, the answer awaited (it may come much later: an edit held for another bot). "allow" / "ask" / "deny"."""
    import re
    decision = "allow"
    for n, (matcher, callback) in enumerate(hooks):
        if not re.fullmatch(matcher, name):
            continue
        rid = "hook-%s-%d" % (tid, n)
        send({"type": "control_request", "request_id": rid, "request": {"subtype": "hook_callback", "callback_id": callback, "tool_use_id": tid,
              "input": {"hook_event_name": "PreToolUse", "session_id": session, "cwd": cwd, "tool_name": name, "tool_input": tool_input,
                        "tool_use_id": tid}}})
        while True:
            m = json.loads(read_fresh())
            if m.get("type") == "control_response" and m.get("response", {}).get("request_id") == rid:
                out = m.get("response", {}).get("response", {}).get("hookSpecificOutput", {}) or {}
                d = out.get("permissionDecision")
                if d in ("deny", "ask"):
                    decision = d
                break
            pending.append(json.dumps(m) + "\n")
        if decision == "deny":
            break
    if decision == "ask":
        # a permission prompt, as Claude Code raises one when a hook says "ask"
        rid = "perm-" + tid
        send({"type": "control_request", "request_id": rid, "request": {"subtype": "can_use_tool", "tool_name": name, "input": tool_input,
              "tool_use_id": tid}})
        while True:
            m = json.loads(read_fresh())
            if m.get("type") == "control_response" and m.get("response", {}).get("request_id") == rid:
                body = m.get("response", {}).get("response", {}) or {}
                decision = "allow" if body.get("behavior") == "allow" else "deny"
                break
            pending.append(json.dumps(m) + "\n")
    if os.environ.get("FAKE_CLAUDE_HOOK_LOG"):
        with open(os.environ["FAKE_CLAUDE_HOOK_LOG"], "a") as f:
            f.write(json.dumps({"session": session, "tool": name, "file": tool_input.get("file_path", ""), "decision": decision, "at": time.time()}) + "\n")
    return decision


context = [24000]  # what the fake's context window holds (its usage lines say it)


def usage_now(prompt):
    # the context grows each turn; "big" fills it to 85% of 200k, "huge" to 92%; "/compact" empties it
    if "overflow" in prompt:
        context[0] = 214000  # more than the 200k it reports: a 1M-context model
    elif "huge" in prompt:
        context[0] = 184000
    elif "big" in prompt:
        context[0] = 170000
    else:
        context[0] += 6000
    return {"input_tokens": 12, "cache_read_input_tokens": context[0] - 2012, "cache_creation_input_tokens": 2000, "output_tokens": 40}


def stuck_mode(prompt):
    """A turn that hangs: "hangtool" (a Bash call whose result never comes, stdin no longer read),
    "hangsilent" (nothing after the init line), "exitmid" (dies mid-turn), "dieafter:<s>" (dies mid-turn after s seconds), "exitleak" (dies mid-turn while a
    child it started keeps its stdout open), "longturn:<s>" (a turn that talks every second for s seconds,
    then ends), "question" (an AskUserQuestion asked, its answer awaited). True when the turn was handled."""
    words = prompt.split()
    if "hangtool" in words or "hangsilent" in words:
        if "hangtool" in words:
            use = {"type": "assistant", "message": {"id": "msg_hang", "role": "assistant", "model": "claude-opus-5-5", "content": [
                {"type": "tool_use", "id": "toolu_hang", "name": "Bash", "input": {"command": "sleep 99999", "description": "Wait"}}]}}
            send(dict(use, session_id=session))
            keep(dict(use, timestamp=now()))
        while True:  # stdin is not read any more: what the host sends waits in the pipe
            time.sleep(3600)
    # "dieafter:<s>": works s seconds, then dies mid-turn like "exitmid" (a session out of sight fails)
    for w in words:
        if w.startswith("dieafter:"):
            send({"type": "assistant", "message": {"id": "msg_dying", "role": "assistant", "model": "claude-opus-5-5",
                  "content": [{"type": "text", "text": "Working on it..."}]}, "session_id": session})
            time.sleep(float(w[9:] or "3"))
            sys.stderr.write("fake claude: died mid-turn\n")
            sys.stderr.flush()
            os._exit(1)
    if "exitmid" in words or "exitleak" in words:
        send({"type": "assistant", "message": {"id": "msg_dying", "role": "assistant", "model": "claude-opus-5-5",
              "content": [{"type": "text", "text": "Working on it..."}]}, "session_id": session})
        if "exitleak" in words:
            subprocess.Popen(["sleep", "600"], stdout=sys.stdout, stderr=sys.stderr, start_new_session=True)
        sys.stderr.write("fake claude: died mid-turn\n")
        sys.stderr.flush()
        os._exit(1)
    for w in words:
        if w.startswith("longturn:"):
            for i in range(int(w[9:] or "30")):
                send({"type": "assistant", "message": {"id": "msg_long_%d" % i, "role": "assistant", "model": "claude-opus-5-5",
                      "content": [{"type": "text", "text": "step %d" % i}]}, "session_id": session})
                time.sleep(1)
            send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 1000, "num_turns": 1, "result": "done",
                  "session_id": session, "total_cost_usd": 0.01, "usage": usage_now(prompt)})
            return True
    if "question" in words:
        rid = "ask-%d" % int(time.time() * 1000)
        send({"type": "control_request", "request_id": rid, "request": {"subtype": "can_use_tool", "tool_name": "AskUserQuestion",
              "input": {"questions": [{"question": "Which one?", "header": "Pick", "multiSelect": False,
                                       "options": [{"label": "A", "description": "a"}, {"label": "B", "description": "b"}]}]},
              "tool_use_id": "toolu_ask"}})
        while True:
            m = json.loads(read_line())
            if m.get("type") == "control_response" and m.get("response", {}).get("request_id") == rid:
                break
            pending.append(json.dumps(m) + "\n")
        text = "You answered."
        send({"type": "assistant", "message": {"id": "msg_q", "role": "assistant", "model": "claude-opus-5-5", "content": [{"type": "text", "text": text}]},
              "session_id": session})
        send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 500, "num_turns": 1, "result": text, "session_id": session,
              "total_cost_usd": 0.01, "usage": usage_now(prompt)})
        return True
    return False



# ---- the planner (Plan Review, src/plan): "makeplan" investigates (reads, searches, a command, a reviewer
# subagent) then proposes a markdown plan with ExitPlanMode (a can_use_tool request, as plan mode does);
# feedback on the proposal (a denial's message) and Plan Review's messages ("[Plan Review] ...") are answered:
# a question, "Grill this plan" (the structured list), "Apply this" (the plan revised, proposed again),
# "The user edited the plan" (acknowledged). FAKE_CLAUDE_LOG has every line the host sent (the edit diffs).
plan_state = {"text": None, "n": 0}
PLAN_V1 = """# Parser fix plan

Fix the crash on nested parentheses.

## Context
The crash is in `src/parser.c` (parse_expr recurses without a depth limit); src/lexer.h defines the tokens.

## Steps
1. Add a depth counter to parse_expr in src/parser.c.
2. Return an error token past depth 256.
3. Update the callers in src/eval.c.

## Rollout
Ship behind the PARSER_DEPTH flag and remove it after a week.
"""


def tool_step(tid, name, tinput, out, failed=False):
    use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [
        {"type": "tool_use", "id": tid, "name": name, "input": tinput}]}}
    res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
        {"type": "tool_result", "tool_use_id": tid, "content": out, "is_error": failed}]}}
    send(dict(use, session_id=session))
    keep(dict(use, timestamp=now()))
    time.sleep(0.05)
    send(dict(res, session_id=session))
    keep(res)


def say_text(text, mid):
    msg = {"type": "assistant", "message": {"id": mid, "role": "assistant", "model": "claude-opus-5-5", "content": [{"type": "text", "text": text}]}}
    send(dict(msg, session_id=session))
    keep(dict(msg, timestamp=now()))


def end_turn(text):
    send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 800, "num_turns": 1, "result": text, "session_id": session,
          "total_cost_usd": 0.02, "usage": usage_now("")})


def planner_answer(prompt):
    """What the planner says to a Plan Review message / a feedback."""
    if "Grill this plan" in prompt:
        return ("- [assumption] (Section: Context) parse_expr is the only recursive entry point; I did not check parse_stmt.\n"
                "- [unverified] (Section: Rollout) The PARSER_DEPTH flag does not exist yet; I never looked for a flags file.\n"
                "- [risk] (Section: Steps) A depth of 256 may reject valid generated code.\n"
                "- [missing] (Section: Steps) No regression test for nested parentheses.\n"
                "- [alternative] (Section: Steps) An explicit stack instead of recursion; rejected as a bigger change.\n"
                "- [question] (Section: Rollout) Should the flag default to on?")
    if "The user edited the plan" in prompt:
        added = [l[1:].strip() for l in prompt.splitlines() if l.startswith("+") and not l.startswith("+++")]
        return "Acknowledged your edits (%d line%s added: %s). Nothing breaks; I will follow the edited plan." % (
            len(added), "" if len(added) == 1 else "s", "; ".join(added)[:200])
    if "Apply this to the plan" in prompt:
        return "Updated the plan: a regression test step is in."
    if "A question about your plan" in prompt:
        q = [l for l in prompt.splitlines() if l and not l.startswith(">") and not l.startswith("[Plan Review]") and not l.startswith("Answer briefly")
             and not l.startswith("(plan-review ref")]
        return "About \"%s\": I read src/parser.c and searched for parse_expr; the counter goes first because the callers only need the error token." % (
            q[0] if q else "that")
    return "OK, I will keep planning."


def propose():
    """ExitPlanMode with the current plan: (allowed, message from the host)"""
    plan_state["n"] += 1
    tid = "toolu_plan_%d" % plan_state["n"]
    use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [
        {"type": "tool_use", "id": tid, "name": "ExitPlanMode", "input": {"plan": plan_state["text"]}}]}}
    send(dict(use, session_id=session))
    keep(dict(use, timestamp=now()))
    rid = "planperm-%d" % plan_state["n"]
    send({"type": "control_request", "request_id": rid, "request": {"subtype": "can_use_tool", "tool_name": "ExitPlanMode",
          "input": {"plan": plan_state["text"]}, "tool_use_id": tid}})
    while True:
        m = json.loads(read_line())
        if m.get("type") == "control_response" and m.get("response", {}).get("request_id") == rid:
            break
        pending.append(json.dumps(m) + "\n")
    answer = m["response"].get("response", {})
    allowed = answer.get("behavior") == "allow"
    if allowed:
        plan_state["text"] = answer.get("updatedInput", {}).get("plan", plan_state["text"])
    res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
        {"type": "tool_result", "tool_use_id": tid, "is_error": not allowed,
         "content": "User has approved your plan." if allowed else answer.get("message", "The user doesn't want to proceed.")}]}}
    send(dict(res, session_id=session))
    keep(res)
    return allowed, answer.get("message", "")


def plan_loop(text):
    while True:
        allowed, message = propose()
        if allowed:
            first = [l for l in plan_state["text"].splitlines() if l.startswith("1.")]
            text = "Plan approved. Starting with: %s" % (first[0] if first else "step 1")
            say_text(text, "msg_approved_%d" % plan_state["n"])
            return text
        text = planner_answer(message)
        say_text(text, "msg_feedback_%d" % plan_state["n"])
        if "Apply this to the plan" in message:
            plan_state["text"] += "\n## Regression test\n- Add a nested-parentheses case to tests/test_parser.py.\n"
            continue
        if "[Plan Review]" in message:
            continue  # answered: the same plan proposed again
        return text


def write_plan_file():
    path = plan_state["file"]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", newline="\n") as f:
        f.write(plan_state["text"])
    plan_state["n"] += 1
    tool_step("toolu_write_%d" % plan_state["n"], "Write", {"file_path": path, "content": plan_state["text"]}, "File created successfully at: " + path)


def planner_mode(prompt):
    if "makeplan" in prompt.split():
        plan_state["text"] = PLAN_V1
        parser = os.path.join(cwd, "src", "parser.c")
        tool_step("toolu_r1", "Read", {"file_path": parser}, open(parser).read() if os.path.exists(parser) else "int parse_expr(void);\n")
        tool_step("toolu_g1", "Grep", {"pattern": "parse_expr", "path": os.path.join(cwd, "src")}, "src/parser.c:3\nsrc/eval.c:7")
        tool_step("toolu_gl", "Glob", {"pattern": "src/**/*.c"}, "src/parser.c\nsrc/eval.c")
        tool_step("toolu_b1", "Bash", {"command": "git log -3 --oneline", "description": "Recent commits"}, "abc123 parser: speedups")
        tool_step("toolu_t1", "Task", {"description": "Review the draft plan", "subagent_type": "plan-reviewer", "prompt": "review"},
                  "The plan is sound; consider a regression test.")
        say_text("I looked at the parser; here is my plan.", "msg_plan_intro")
        end_turn(plan_loop(""))
        return True
    if "writeplan" in prompt.split():
        # a plan FILE (docs/planos/plano-parser.md), as planners of a team workflow write them
        plan_state["text"] = PLAN_V1
        plan_state["file"] = os.path.join(cwd, "docs", "planos", "plano-parser.md")
        parser = os.path.join(cwd, "src", "parser.c")
        tool_step("toolu_r1", "Read", {"file_path": parser}, open(parser).read() if os.path.exists(parser) else "")
        tool_step("toolu_g1", "Grep", {"pattern": "parse_expr", "path": os.path.join(cwd, "src")}, "src/parser.c:3")
        write_plan_file()
        text = "The plan is in docs/planos/plano-parser.md."
        say_text(text, "msg_wrote_plan")
        end_turn(text)
        return True
    if prompt.startswith("[Plan Review]"):
        if plan_state["text"] is None:
            plan_state["text"] = PLAN_V1
        text = planner_answer(prompt)
        say_text(text, "msg_review_%d" % int(time.time() * 1000))
        if "Apply this to the plan" in prompt:
            if os.path.exists(plan_state.get("file") or "") or "Update the plan file" in prompt:
                if not plan_state.get("file"):
                    plan_state["file"] = prompt.split("Update the plan file ", 1)[1].split(" with that change", 1)[0]
                plan_state["text"] = open(plan_state["file"]).read()
                plan_state["text"] += "\n## Regression test\n- Add a nested-parentheses case to tests/test_parser.py.\n"
                write_plan_file()
            else:
                plan_state["text"] += "\n## Regression test\n- Add a nested-parentheses case to tests/test_parser.py.\n"
                text = plan_loop(text)
        end_turn(text)
        return True
    return False


def resolve_conflict(prompt):
    import re
    m = re.search(r"\(File: ([^)]+)\)", prompt)
    path = m.group(1) if m else ""
    mode = os.environ.get("FAKE_CLAUDE_RESOLVE", "")
    if mode == "once":  # fails the first attempt, succeeds once told why it was not accepted
        mode = "" if "attempt was not accepted" in prompt or "attempts were not accepted" in prompt else "markers"
    elif mode == "twice":  # fails until another bot takes it over
        mode = "" if "Another bot's attempts were not accepted" in prompt else "markers"
    if os.environ.get("FAKE_CLAUDE_RESOLVE_WAIT"):
        time.sleep(num(os.environ["FAKE_CLAUDE_RESOLVE_WAIT"]))
    if not path or not os.path.exists(path) or mode == "nothing":
        end_turn("Nothing to merge.")
        return
    before = open(path).read()
    text = before
    pairs = re.findall(r"\nA \([^\n]*\):\n```\n(.*?)```\nB \([^\n]*\):\n```\n(.*?)```\n", prompt, re.S)
    for a, b in pairs:
        if mode == "markers":
            merged = "<<<<<<< A\n" + a + "=======\n" + b + ">>>>>>> B\n"
        else:
            merged = a + b
        if b and b in text:
            text = text.replace(b, merged, 1)
    if mode == "drop":  # the conflict merged but another change lost (its last line dropped): rejected
        text = "".join(text.splitlines(True)[:-1])
    tid = "toolu_resolve_%d" % (int(time.time() * 1000) % 100000)
    tool = {"type": "tool_use", "id": tid, "name": "Edit", "input": {"file_path": path, "old_string": "x", "new_string": "y"}}
    use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [tool]}}
    send(dict(use, session_id=session))
    keep(dict(use, timestamp=now()))
    pre_tool_use(tool["name"], tool["input"], tid)
    open(path, "w", newline="\n").write(text)
    res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
        {"type": "tool_result", "tool_use_id": tid, "content": "The file was updated."}]}, "toolUseResult": {"filePath": path, "originalFile": before}}
    send(dict(res, session_id=session))
    keep(res)
    if os.environ.get("FAKE_CLAUDE_RESOLVE_LINGER"):  # its turn goes on after the write (another bot may write it meanwhile)
        time.sleep(num(os.environ["FAKE_CLAUDE_RESOLVE_LINGER"]))
    end_turn("Merged both: kept A's and B's change of each conflicting part.")


def turn(prompt, content=None):
    if prompt.strip().startswith("/compact"):
        pre = context[0]
        context[0] = 9000
        send({"type": "system", "subtype": "init", "session_id": session, "cwd": cwd, "model": "claude-opus-5-5", "permissionMode": "default",
              "tools": ["Edit", "Bash"], "mcp_servers": [{"name": "odin", "status": "connected"}]})
        send({"type": "system", "subtype": "compact_boundary", "session_id": session, "compact_metadata": {"trigger": "manual", "pre_tokens": pre}})
        send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 900, "num_turns": 1, "result": "", "session_id": session,
              "total_cost_usd": 0.01, "usage": {"input_tokens": 3, "cache_read_input_tokens": 0, "cache_creation_input_tokens": 0, "output_tokens": 900},
              "modelUsage": {"claude-opus-5-5": {"inputTokens": 3, "outputTokens": 900, "contextWindow": 200000}}})
        return
    send({"type": "system", "subtype": "init", "session_id": session, "cwd": cwd, "model": "claude-opus-5-5", "permissionMode": "default",
          "tools": ["Edit", "Bash"], "mcp_servers": [{"name": "odin", "status": "connected"}]})
    # the message as sent (its image blocks too, as Claude Code keeps them: a replay shows the pictures)
    keep({"type": "user", "timestamp": now(), "message": {"role": "user", "content": content if isinstance(content, list) else prompt}})
    # the stuck sessions (session/stuck): a turn that never ends, in the ways an engine can leave one
    if planner_mode(prompt):  # before the stuck modes: its messages say "question"
        return
    if stuck_mode(prompt):
        return
    # Odin's conflict resolver (workspace/conflict_resolver): the file named "File: <path>" merged, each
    # conflict's A lines then B lines in place of B's ($FAKE_CLAUDE_RESOLVE=markers: git's markers left in; =drop: the last line lost;
    # =nothing: the file left as it is)
    if prompt.startswith("[Odin conflict resolver]"):
        resolve_conflict(prompt)
        return
    # "stale:<a>@<n>": the file read now, then (after "wait:") written whole from that stale copy with
    # line n changed: a bot that never saw another's write in between (it is lost unless Odin merges)
    stale = {}
    for word in prompt.split():
        if word.startswith("stale:") and "@" in word:
            rel, n = word[6:].rsplit("@", 1)
            path = os.path.join(cwd, rel)
            if os.path.exists(path):
                stale[path] = (open(path).read(), int(n))
    # "wait:<s>": a pause before the rest (the user does something else meanwhile)
    for word in prompt.split():
        if word.startswith("wait:"):
            time.sleep(num(word[5:]))
    # "mcp:<tool>[:k=v;k=v]": that tool of the editor's MCP server called (values with '+' are lists: only,
    # include, exclude, lanes; "true"/"false" booleans); its answer appended to $FAKE_CLAUDE_MCP_LOG
    # "mcplist": the names of the editor's MCP tools (its plugins' too), appended to $FAKE_CLAUDE_MCP_LOG
    if "mcplist" in prompt.split() and os.environ.get("FAKE_CLAUDE_MCP_LOG"):
        with open(os.environ["FAKE_CLAUDE_MCP_LOG"], "a") as f:
            f.write(json.dumps({"tool": "tools/list", "session": session, "answer": list_mcp_tools()}) + "\n")
    for word in prompt.split():
        if not word.startswith("mcp:"):
            continue
        parts = word[4:].split(":", 1)
        args = {}
        for kv in (parts[1].split(";") if len(parts) > 1 else []):
            if "=" not in kv:
                continue
            k, v = kv.split("=", 1)
            args[k] = v.split("+") if k in ("only", "include", "exclude", "lanes") else (v == "true" if v in ("true", "false") else v)
        answer = call_mcp(parts[0], args)
        if os.environ.get("FAKE_CLAUDE_MCP_LOG"):
            with open(os.environ["FAKE_CLAUDE_MCP_LOG"], "a") as f:
                f.write(json.dumps({"tool": parts[0], "session": session, "answer": answer}) + "\n")
    if "permission" in prompt:
        send({"type": "control_request", "request_id": "perm-1", "request": {"subtype": "can_use_tool", "tool_name": "Bash",
              "input": {"command": "make test", "description": "Run the tests"}, "tool_use_id": "toolu_bash_1"}})
        while True:
            m = json.loads(read_line())
            if m.get("type") == "control_response" and m.get("response", {}).get("request_id") == "perm-1":
                break
            pending.append(json.dumps(m) + "\n")
    readme = os.path.join(cwd, "README.md")
    # "edit:<path>": that file (relative to the folder) is the one edited, not README.md
    for word in prompt.split():
        if word.startswith("edit:"):
            readme = os.path.join(cwd, word[5:])
    # "bashwrite:<a>+<b>": a shell command that appends a line to those files (made when missing)
    for word in prompt.split():
        if word.startswith("bashwrite:"):
            targets = [os.path.join(cwd, t) for t in word[10:].split("+") if t]
            command = " && ".join("echo 'by a command' >> %s" % t for t in targets)
            use = {"type": "assistant", "message": {"id": "msg_bash_w", "role": "assistant", "model": "claude-opus-5-5", "content": [
                {"type": "tool_use", "id": "toolu_bash_w", "name": "Bash", "input": {"command": command, "description": "Write files"}}]}}
            send(dict(use, session_id=session))
            keep(dict(use, timestamp=now()))
            time.sleep(0.3)
            for t in targets:
                os.makedirs(os.path.dirname(t), exist_ok=True)
                with open(t, "a") as f:
                    f.write("by a command\n")
            time.sleep(0.3)
            res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
                {"type": "tool_result", "tool_use_id": "toolu_bash_w", "content": "", "is_error": False}]}}
            send(dict(res, session_id=session))
            keep(res)
    # "multiedit:<a>+<b>": an Edit of each (line 2 changed, a line appended), a Write that creates a missing one
    for word in prompt.split():
        if not word.startswith("multiedit:"):
            continue
        for n, rel in enumerate(t for t in word[10:].split("+") if t):
            path = os.path.join(cwd, rel)
            tid = "toolu_multi_%d_%d" % (n, int(time.time() * 1000) % 100000)
            if os.path.exists(path):
                before = open(path).read()
                lines = before.splitlines()
                if len(lines) >= 2:
                    lines[1] = lines[1] + " // changed by the bot"
                lines.append("added by the bot")
                after = "\n".join(lines) + "\n"
                tool = {"type": "tool_use", "id": tid, "name": "Edit", "input": {"file_path": path, "old_string": "x", "new_string": "y"}}
                result = {"filePath": path, "originalFile": before}
            else:
                before = None
                after = "created by the bot\nsecond line\n"
                tool = {"type": "tool_use", "id": tid, "name": "Write", "input": {"file_path": path, "content": after}}
                result = {"type": "create", "filePath": path}
            use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [tool]}}
            send(dict(use, session_id=session))
            keep(dict(use, timestamp=now()))
            # the host's PreToolUse hook first (it may hold the edit until another bot is done with the file)
            if pre_tool_use(tool["name"], tool["input"], tid) == "deny":
                res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
                    {"type": "tool_result", "tool_use_id": tid, "content": "Denied by a hook.", "is_error": True}]}}
                send(dict(res, session_id=session))
                keep(res)
                continue
            # held: the file may have changed meanwhile (another bot's edit): this edit applies to it as it is now
            if os.path.exists(path):
                before = open(path).read()
                lines = before.splitlines()
                if len(lines) >= 2:
                    lines[1] = lines[1] + " // changed by the bot"
                lines.append("added by the bot")
                after = "\n".join(lines) + "\n"
                result = {"filePath": path, "originalFile": before}
            os.makedirs(os.path.dirname(path), exist_ok=True)
            open(path, "w", newline="\n").write(after)
            res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
                {"type": "tool_result", "tool_use_id": tid, "content": "The file was updated."}]}, "toolUseResult": result}
            send(dict(res, session_id=session))
            keep(res)
    for path, (before, n) in stale.items():
        lines = before.splitlines()
        if 0 <= n - 1 < len(lines):
            lines[n - 1] = lines[n - 1] + " // stale edit by the bot"
        after = "\n".join(lines) + "\n"
        tid = "toolu_stale_%d_%d" % (n, int(time.time() * 1000) % 100000)
        tool = {"type": "tool_use", "id": tid, "name": "Write", "input": {"file_path": path, "content": after}}
        use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [tool]}}
        send(dict(use, session_id=session))
        keep(dict(use, timestamp=now()))
        pre_tool_use(tool["name"], tool["input"], tid)
        open(path, "w", newline="\n").write(after)
        res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": tid, "content": "The file was written."}]},
            "toolUseResult": {"type": "update", "filePath": path, "content": after, "originalFile": before}}
        send(dict(res, session_id=session))
        keep(res)
    # "linger:<s>": the turn goes on that long after its edits (its file claims stay)
    for word in prompt.split():
        if word.startswith("linger:") and linger(num(word[7:])):
            return
    # "lineedit:<a>@<n>": an Edit of that file's line n alone (1-based: " // edited by the bot" added to it)
    for word in prompt.split():
        if not word.startswith("lineedit:") or "@" not in word:
            continue
        rel, n = word[9:].rsplit("@", 1)
        path = os.path.join(cwd, rel)
        if not os.path.exists(path):
            continue
        tid = "toolu_line_%s_%d" % (n, int(time.time() * 1000) % 100000)
        before = open(path).read()
        lines = before.splitlines()
        k = int(n) - 1
        if 0 <= k < len(lines):
            lines[k] = lines[k] + " // edited by the bot"
        after = "\n".join(lines) + "\n"
        tool = {"type": "tool_use", "id": tid, "name": "Edit", "input": {"file_path": path, "old_string": "x", "new_string": "y"}}
        use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [tool]}}
        send(dict(use, session_id=session))
        keep(dict(use, timestamp=now()))
        open(path, "w", newline="\n").write(after)
        res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": tid, "content": "The file was updated."}]}, "toolUseResult": {"filePath": path, "originalFile": before}}
        send(dict(res, session_id=session))
        keep(res)
    # "deniededit:<a>": an Edit of that file the user denied (the tool_use, then an error result; the file untouched)
    for word in prompt.split():
        if not word.startswith("deniededit:"):
            continue
        path = os.path.join(cwd, word[11:])
        tid = "toolu_denied_%d" % (int(time.time() * 1000) % 100000)
        tool = {"type": "tool_use", "id": tid, "name": "Edit", "input": {"file_path": path, "old_string": "x", "new_string": "y"}}
        use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [tool]}}
        send(dict(use, session_id=session))
        keep(dict(use, timestamp=now()))
        time.sleep(0.3)
        res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": tid, "content": "The user doesn't want to proceed with this tool use. The tool use was rejected.",
             "is_error": True}]}}
        send(dict(res, session_id=session))
        keep(res)
    # "rmcmd:<a>+<b>": a shell command that deletes those files
    for word in prompt.split():
        if word.startswith("rmcmd:"):
            targets = [os.path.join(cwd, t) for t in word[6:].split("+") if t]
            use = {"type": "assistant", "message": {"id": "msg_rm", "role": "assistant", "model": "claude-opus-5-5", "content": [
                {"type": "tool_use", "id": "toolu_rm", "name": "Bash", "input": {"command": "rm " + " ".join(targets), "description": "Delete files"}}]}}
            send(dict(use, session_id=session))
            keep(dict(use, timestamp=now()))
            time.sleep(0.3)
            for t in targets:
                if os.path.exists(t):
                    os.remove(t)
            time.sleep(0.3)
            res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
                {"type": "tool_result", "tool_use_id": "toolu_rm", "content": "", "is_error": False}]}}
            send(dict(res, session_id=session))
            keep(res)
    # "openfile": the editor's MCP open_file on the edited file
    if "openfile" in prompt:
        call_mcp("open_file", {"path": readme, "line": 1})
    # "askq": the editor's MCP ask_user (waits for the answer)
    if "askq" in prompt:
        call_mcp("ask_user", {"question": "Keep going?", "options": ["yes", "no"]})
    if any(w in prompt for w in ("big", "huge", "overflow")) and os.path.exists(readme):
        # what fills a context: a big read (~9k tokens), a command that fails, the same file read again
        steps = [("toolu_read_1", "Read", {"file_path": readme}, ("README line\n" * 3000), False),
                 ("toolu_bash_fail", "Bash", {"command": "make test", "description": "Run the tests"}, "make: *** No rule to make target 'test'.  Stop.", True),
                 ("toolu_read_2", "Read", {"file_path": readme}, ("README line\n" * 3000), False)]
        for tid, name, tinput, out, failed in steps:
            use = {"type": "assistant", "message": {"id": "msg_" + tid, "role": "assistant", "model": "claude-opus-5-5", "content": [
                {"type": "tool_use", "id": tid, "name": name, "input": tinput}]}}
            res = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
                {"type": "tool_result", "tool_use_id": tid, "content": out, "is_error": failed}]}}
            send(dict(use, session_id=session))
            keep(dict(use, timestamp=now()))
            send(dict(res, session_id=session))
            keep(res)
    if os.path.exists(readme):
        before = open(readme).read()
        lines = before.splitlines()
        after = before + "Edited on the remote by Claude.\n"
        open(readme, "w", newline="\n").write(after)
        use = {"type": "assistant", "message": {"id": "msg_edit", "role": "assistant", "model": "claude-opus-5-5", "content": [
            {"type": "tool_use", "id": "toolu_edit_1", "name": "Edit", "input": {"file_path": readme, "old_string": lines[-1] if lines else "",
                                                                                 "new_string": "Edited on the remote by Claude."}}]}}
        n = len(lines)
        result = {"filePath": readme, "originalFile": before, "structuredPatch": [
            {"oldStart": n, "oldLines": 1, "newStart": n, "newLines": 2, "lines": [" " + (lines[-1] if lines else ""), "+Edited on the remote by Claude."]}]}
        done = {"type": "user", "timestamp": now(), "message": {"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": "toolu_edit_1", "content": "The file was updated."}]}, "toolUseResult": result}
        send(dict(use, session_id=session))
        keep(dict(use, timestamp=now()))
        send(dict(done, session_id=session))
        keep(done)
    marked = call_mcp("mark_for_review", {"files": [{"path": readme, "note": "edited on the remote"}], "summary": "README on " + socket.gethostname()})
    text = "Done on the remote host in %s. mark_for_review: %s" % (cwd, marked)
    # "say:<words+joined+by+plus>": the answer's text
    for word in prompt.split():
        if word.startswith("say:"):
            text = word[4:].replace("+", " ")
    # a bot's handoff asks for a STATUS line (flow/flow_model's report contract): it ends with one
    if "`STATUS: <word>`" in prompt:
        text += "\n\nSTATUS: READY"
    usage = usage_now(prompt)
    answer = {"type": "assistant", "message": {"id": "msg_answer", "role": "assistant", "model": "claude-opus-5-5", "content": [{"type": "text", "text": text}],
                                               "usage": usage}}
    send(dict(answer, session_id=session))
    keep(dict(answer, timestamp=now()))
    send({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 1200, "num_turns": 1, "result": text, "session_id": session,
          "total_cost_usd": 0.04, "usage": usage,
          "modelUsage": {"claude-opus-5-5": {"inputTokens": usage["input_tokens"], "cacheReadInputTokens": usage["cache_read_input_tokens"],
                                             "outputTokens": usage["output_tokens"], "contextWindow": 200000}}})


while True:
    line = read_line().strip()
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
            for event, matchers in ((msg.get("request", {}).get("hooks") or {}).items()):
                if event == "PreToolUse":
                    for m in matchers or []:
                        for cb in m.get("hookCallbackIds", []):
                            hooks.append((m.get("matcher") or ".*", cb))
            body = {"models": [{"value": "default", "displayName": "Default (Opus 5.5)", "resolvedModel": "claude-opus-5-5"},
                               {"value": "haiku", "displayName": "Haiku", "resolvedModel": "claude-haiku"}],
                    "current_permission_mode": "default", "commands": []}
        send({"type": "control_response", "response": {"subtype": "success", "request_id": msg.get("request_id"), "response": body}})
    elif kind == "user":
        content = msg.get("message", {}).get("content")
        if isinstance(content, list):
            prompt = " ".join(c.get("text", "") for c in content if isinstance(c, dict))
        else:
            prompt = str(content)
        # what Odin tells before the user's own words (the other engines' turns of the session, a handoff)
        # holds words of earlier messages: only what follows it is asked now
        for end in ("</odin_handoff>", "</odin-context>"):
            if end in prompt:
                prompt = prompt.rsplit(end, 1)[1].lstrip()
        turn(prompt, content)
