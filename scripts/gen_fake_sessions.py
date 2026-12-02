#!/usr/bin/env python3
"""Fake Claude Code transcripts for the session-loading benchmark.

Writes <home>/.claude/projects/<slug>/<id>.jsonl (and <id>/subagents/agent-*.jsonl)
for a project folder: many small sessions and a few huge ones (hundreds of turns,
tool calls, big diffs and code blocks, subagents). Never point it at a real home.

  gen_fake_sessions.py --home /tmp/sesx/home --project /tmp/sesx/proj \
      [--sessions 200] [--huge 3] [--huge-mb 20]

--board: instead, the tasks of the Agents Board (src/board) for a few projects (the folders next to
--project: <project>, <project>-api, <project>-web) over the last days: edits, commits and pushes,
builds and tests that pass or fail, pipelines, merge requests, subagents (foreground with their own
transcripts, background ones ending with a task notification), background commands, a usage limit,
a task stopped by the user.

  gen_fake_sessions.py --board --home /tmp/bdx/home --project /tmp/bdx/work/sample-app
"""
import argparse
import json
import os
import random
import re
import uuid
from datetime import datetime, timedelta, timezone

WORDS = ("alpha beta gamma delta value item index buffer render layout widget model parser "
         "config option thread worker cache entry block chunk frame scroll window panel list "
         "table column row header footer source target result status update refresh").split()


def words(rng, n):
    return " ".join(rng.choice(WORDS) for _ in range(n))


def code(rng, lines):
    out = []
    for i in range(lines):
        indent = "\t" * rng.randint(0, 3)
        kind = rng.randint(0, 5)
        if kind == 0:
            out.append(f"{indent}// {words(rng, 8)}")
        elif kind == 1:
            out.append(f"{indent}int {rng.choice(WORDS)}_{i} = {rng.choice(WORDS)}({rng.randint(0, 999)});")
        elif kind == 2:
            out.append(f"{indent}if ({rng.choice(WORDS)} > {rng.randint(0, 99)}) {{")
        elif kind == 3:
            out.append(f"{indent}}}")
        elif kind == 4:
            out.append(f"{indent}return {rng.choice(WORDS)}.{rng.choice(WORDS)}();")
        else:
            out.append(f"{indent}std::string s = \"{words(rng, 5)}\";")
    return "\n".join(out)


def markdown(rng, big):
    parts = [f"## {words(rng, 3).title()}", words(rng, 40), ""]
    for _ in range(rng.randint(2, 6)):
        parts.append(f"- **{rng.choice(WORDS)}**: {words(rng, 12)} `src/{rng.choice(WORDS)}.cpp:{rng.randint(1, 400)}`")
    parts.append("")
    if big or rng.random() < 0.4:
        parts.append("```cpp\n" + code(rng, rng.randint(20, 120 if big else 40)) + "\n```")
    if rng.random() < 0.3:
        parts.append("| name | value | note |\n|---|---|---|")
        for _ in range(rng.randint(3, 10)):
            parts.append(f"| {rng.choice(WORDS)} | {rng.randint(0, 9999)} | {words(rng, 4)} |")
    parts.append(words(rng, 30))
    return "\n".join(parts)


class Writer:
    def __init__(self, path, session, cwd, start, rng, sidechain=False, agent_id=None):
        self.f = open(path, "w", encoding="utf-8")
        self.session, self.cwd, self.t, self.rng = session, cwd, start, rng
        self.parent = None
        self.sidechain, self.agent_id = sidechain, agent_id

    def line(self, obj):
        self.t += timedelta(seconds=self.rng.randint(1, 20))
        u = str(uuid.UUID(int=self.rng.getrandbits(128)))
        base = {"parentUuid": self.parent, "isSidechain": self.sidechain, "userType": "external", "cwd": self.cwd,
                "sessionId": self.session, "version": "2.0.50", "gitBranch": "main"}
        if self.agent_id:
            base["agentId"] = self.agent_id
        base.update(obj)
        base["uuid"] = u
        base["timestamp"] = self.t.strftime("%Y-%m-%dT%H:%M:%S.") + f"{self.t.microsecond // 1000:03d}Z"
        self.parent = u
        self.f.write(json.dumps(base, ensure_ascii=False) + "\n")

    def user(self, text):
        self.line({"type": "user", "message": {"role": "user", "content": text}})

    def assistant(self, block, msg_id):
        self.line({"type": "assistant", "requestId": "req_" + msg_id[4:],
                   "message": {"id": msg_id, "type": "message", "role": "assistant", "model": "claude-model",
                               "content": [block], "stop_reason": None,
                               "usage": {"input_tokens": 10, "output_tokens": 200}}})

    def result(self, tool_id, content, extra=None):
        obj = {"type": "user", "message": {"role": "user", "content": [
            {"tool_use_id": tool_id, "type": "tool_result", "content": content}]}}
        if extra is not None:
            obj["toolUseResult"] = extra
        self.line(obj)

    def close(self):
        self.f.close()


def tool_turn(w, rng, cwd, big, subagent_dir=None):
    msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    kind = rng.choice(["Read", "Edit", "Bash", "Grep", "Write", "Edit", "Read"])
    tid = "toolu_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    path = f"{cwd}/src/{rng.choice(WORDS)}/{rng.choice(WORDS)}.cpp"
    if kind == "Read":
        w.assistant({"type": "tool_use", "id": tid, "name": "Read", "input": {"file_path": path}}, msg)
        body = code(rng, rng.randint(50, 400 if big else 100))
        numbered = "\n".join(f"{i + 1:>6}→{l}" for i, l in enumerate(body.split("\n")))
        w.result(tid, numbered, {"type": "text", "file": {"filePath": path, "content": body, "numLines": body.count("\n") + 1}})
    elif kind == "Edit":
        old = code(rng, rng.randint(3, 30 if big else 10))
        new = code(rng, rng.randint(3, 40 if big else 12))
        w.assistant({"type": "tool_use", "id": tid, "name": "Edit", "input": {"file_path": path, "old_string": old, "new_string": new}}, msg)
        original = code(rng, rng.randint(100, 800 if big else 150))
        hunk = {"oldStart": 10, "oldLines": old.count("\n") + 1, "newStart": 10, "newLines": new.count("\n") + 1,
                "lines": ["-" + l for l in old.split("\n")] + ["+" + l for l in new.split("\n")]}
        w.result(tid, f"The file {path} has been updated.", {"filePath": path, "oldString": old, "newString": new,
                                                             "originalFile": original, "structuredPatch": [hunk], "userModified": False})
    elif kind == "Write":
        content = code(rng, rng.randint(30, 300 if big else 60))
        w.assistant({"type": "tool_use", "id": tid, "name": "Write", "input": {"file_path": path, "content": content}}, msg)
        w.result(tid, f"File created successfully at: {path}", {"type": "create", "filePath": path, "content": content, "structuredPatch": []})
    elif kind == "Bash":
        cmd = rng.choice(["cmake --build build -j10", "git status --short", "ctest --output-on-failure", "ls -la src", "git diff --stat"])
        w.assistant({"type": "tool_use", "id": tid, "name": "Bash", "input": {"command": cmd, "description": words(rng, 4)}}, msg)
        out = "\n".join(f"[{i}/{200}] Building CXX object src/{rng.choice(WORDS)}.cpp.o" for i in range(rng.randint(5, 200 if big else 30)))
        w.result(tid, out, {"stdout": out, "stderr": "", "interrupted": False, "isImage": False})
    else:
        pat = rng.choice(WORDS)
        w.assistant({"type": "tool_use", "id": tid, "name": "Grep", "input": {"pattern": pat, "path": cwd + "/src"}}, msg)
        out = "\n".join(f"src/{rng.choice(WORDS)}.cpp:{rng.randint(1, 900)}:  {words(rng, 6)}" for _ in range(rng.randint(3, 60)))
        w.result(tid, out, {"mode": "content", "numFiles": 9, "content": out})


def agent_turn(w, rng, cwd, session_dir, n):
    msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    tid = "toolu_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    task = words(rng, 6)
    w.assistant({"type": "tool_use", "id": tid, "name": "Task",
                 "input": {"description": task, "prompt": words(rng, 60), "subagent_type": "general-purpose"}}, msg)
    agent_id = uuid.UUID(int=rng.getrandbits(128)).hex[:8]
    sub_dir = os.path.join(session_dir, "subagents")
    os.makedirs(sub_dir, exist_ok=True)
    sw = Writer(os.path.join(sub_dir, f"agent-{agent_id}.jsonl"), w.session, cwd, w.t, rng, sidechain=True, agent_id=agent_id)
    sw.user(words(rng, 60))
    for _ in range(n):
        tool_turn(sw, rng, cwd, False)
    m2 = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    report = markdown(rng, False)
    sw.assistant({"type": "text", "text": report}, m2)
    sw.close()
    w.result(tid, [{"type": "text", "text": report}], {"status": "completed", "prompt": task, "agentId": agent_id,
                                                       "content": [{"type": "text", "text": report}], "totalDurationMs": 51234,
                                                       "totalTokens": 21400, "totalToolUseCount": n})


def session(path, sid, cwd, start, rng, turns, big, target_bytes=0):
    w = Writer(path, sid, cwd, start, rng)
    session_dir = path[:-len(".jsonl")]
    t = 0
    while True:
        w.user(("Please " if t == 0 else "") + words(rng, rng.randint(8, 40)))
        for _ in range(rng.randint(0, 2)):
            msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
            w.assistant({"type": "thinking", "thinking": words(rng, 60), "signature": "x" * 40}, msg)
        for _ in range(rng.randint(1, 8 if big else 4)):
            tool_turn(w, rng, cwd, big)
        if big and rng.random() < 0.08:
            agent_turn(w, rng, cwd, session_dir, rng.randint(5, 30))
        msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
        w.assistant({"type": "text", "text": markdown(rng, big)}, msg)
        t += 1
        if target_bytes:
            if w.f.tell() >= target_bytes and t >= turns:
                break
        elif t >= turns:
            break
    w.close()
    return t


# ---- the Agents Board's tasks ----------------------------------------------------------------

class BoardSession:
    """one session written line by line with chosen times (the board reads times, tools, results)"""

    def __init__(self, out, cwd, start, rng, branch="main"):
        self.rng, self.cwd, self.branch = rng, cwd, branch
        self.sid = str(uuid.UUID(int=rng.getrandbits(128)))
        self.path = os.path.join(out, self.sid + ".jsonl")
        self.dir = os.path.join(out, self.sid)
        self.w = Writer(self.path, self.sid, cwd, start, rng)
        self.n = 0

    def ids(self):
        self.n += 1
        return f"msg_{self.sid[:8]}_{self.n}", f"toolu_{self.sid[:8]}_{self.n}"

    def line(self, obj, w=None):
        w = w or self.w
        obj.setdefault("gitBranch", self.branch)
        w.line(obj)

    def prompt(self, text, w=None):
        self.line({"type": "user", "message": {"role": "user", "content": text}}, w)

    def say(self, text, w=None, tokens=(1800, 420)):
        msg, _ = self.ids()
        self.line({"type": "assistant", "message": {"id": msg, "role": "assistant", "model": "claude-model", "content": [{"type": "text", "text": text}],
                                                    "usage": {"input_tokens": tokens[0], "output_tokens": tokens[1]}}}, w)

    def tool(self, name, inp, out, error=False, extra=None, w=None):
        msg, tid = self.ids()
        self.line({"type": "assistant", "message": {"id": msg, "role": "assistant", "model": "claude-model",
                                                    "content": [{"type": "tool_use", "id": tid, "name": name, "input": inp}],
                                                    "usage": {"input_tokens": self.rng.randint(400, 3000), "output_tokens": self.rng.randint(40, 300)}}}, w)
        if out is None:
            return tid
        obj = {"type": "user", "message": {"role": "user", "content": [{"tool_use_id": tid, "type": "tool_result", "content": out, "is_error": error}]}}
        if extra is not None:
            obj["toolUseResult"] = extra
        self.line(obj, w)
        return tid

    def edit(self, rel, plus, minus, w=None):
        path = f"{self.cwd}/{rel}"
        lines = ["-" + words(self.rng, 5) for _ in range(minus)] + ["+" + words(self.rng, 5) for _ in range(plus)]
        self.tool("Edit", {"file_path": path, "old_string": "a", "new_string": "b"}, f"The file {path} has been updated.",
                  extra={"filePath": path, "structuredPatch": [{"oldStart": 10, "oldLines": minus, "newStart": 10, "newLines": plus, "lines": lines}]}, w=w)

    def write(self, rel, n, w=None):
        path = f"{self.cwd}/{rel}"
        content = "\n".join(words(self.rng, 6) for _ in range(n)) + "\n"
        self.tool("Write", {"file_path": path, "content": content}, f"File created successfully at: {path}",
                  extra={"type": "create", "filePath": path, "content": content, "structuredPatch": []}, w=w)

    def bash(self, cmd, out, error=False, w=None, description=""):
        return self.tool("Bash", {"command": cmd, "description": description}, out, error, w=w)

    def commit(self, subject, w=None):
        h = "%07x" % self.rng.getrandbits(28)
        self.bash(f"git add -A && git commit -m \"{subject}\"", f"[{self.branch} {h}] {subject}\n 3 files changed, 42 insertions(+), 7 deletions(-)", w=w)
        return h

    def push(self, w=None, url=""):
        self.bash(f"git push origin {self.branch}", f"To example.org:team/repo.git\n   1111111..2222222  {self.branch} -> {self.branch}\n{url}", w=w)

    def subagent(self, kind, description, work, report, background=False, fail=False):
        """a subagent: its own transcript (work(writer) writes its steps), its end in the main one"""
        msg, tid = self.ids()
        prompt = f"{description}. Report what you found."
        self.line({"type": "assistant", "message": {"id": msg, "role": "assistant", "model": "claude-model", "content": [
            {"type": "tool_use", "id": tid, "name": "Agent", "input": {"description": description, "prompt": prompt, "subagent_type": kind,
                                                                         "run_in_background": background}}],
                                                    "usage": {"input_tokens": 900, "output_tokens": 80}}})
        agent = "%016x" % self.rng.getrandbits(64)
        os.makedirs(os.path.join(self.dir, "subagents"), exist_ok=True)
        sw = Writer(os.path.join(self.dir, "subagents", f"agent-{agent}.jsonl"), self.sid, self.cwd, self.w.t, self.rng, sidechain=True, agent_id=agent)
        self.prompt(prompt, sw)
        work(sw)
        self.say(report, sw, tokens=(5200, 900))
        sw.close()
        self.w.t = max(self.w.t, sw.t)
        if background:
            self.line({"type": "user", "message": {"role": "user", "content": [{"tool_use_id": tid, "type": "tool_result",
                       "content": f"Async agent launched successfully.\nagentId: {agent} (use SendMessage to talk to it)"}]}})
            return tid, agent
        self.line({"type": "user", "message": {"role": "user", "content": [{"tool_use_id": tid, "type": "tool_result", "is_error": fail,
                   "content": [{"type": "text", "text": report + f"\nagentId: {agent}"}]}]},
                   "toolUseResult": {"status": "failed" if fail else "completed", "agentId": agent, "totalTokens": 6100, "totalToolUseCount": 6,
                                     "totalDurationMs": 95000}})
        return tid, agent

    def note(self, tid, task, status, summary, result=""):
        body = f"<task-notification>\n<task-id>{task}</task-id>\n<tool-use-id>{tid}</tool-use-id>\n<status>{status}</status>\n<summary>{summary}</summary>\n"
        if result:
            body += f"<result>{result}</result>\n"
        self.prompt(body + "</task-notification>")

    def close(self, end_mtime=None):
        self.w.close()
        if end_mtime:
            os.utime(self.path, (end_mtime, end_mtime))


def board_sessions(home, project, rng):
    root = os.path.dirname(os.path.realpath(project))
    name = os.path.basename(project)
    now = datetime.now(timezone.utc)
    made = 0

    def out_for(cwd):
        os.makedirs(cwd, exist_ok=True)
        out = os.path.join(home, ".claude", "projects", re.sub(r"[^A-Za-z0-9]", "-", cwd))
        os.makedirs(out, exist_ok=True)
        return out

    app, api, web = (os.path.join(root, n) for n in (name, name + "-api", name + "-web"))

    # today: a feature end to end (edits, a failing then passing build, tests, a commit, a push, a pipeline, an MR)
    s = BoardSession(out_for(api), api, now - timedelta(hours=3, minutes=10), rng, branch="feat/rate-limits")
    s.prompt("Add per-client rate limits to the public API and open an MR")
    s.edit("src/limits/bucket.go", 64, 3)
    s.write("src/limits/bucket_test.go", 48)
    s.edit("src/http/middleware.go", 22, 6)
    s.bash("go build ./...", "Exit code 1\nsrc/http/middleware.go:41:2: undefined: limits.Take", error=True)
    s.edit("src/http/middleware.go", 2, 1)
    s.bash("go build ./...", "")
    s.bash("go test ./...", "ok  \texample.org/api/limits\t0.412s\nok  \texample.org/api/http\t1.090s")
    s.commit("Per-client rate limits on the public API")
    s.push(url="remote: View pipeline: https://gitlab.example.org/team/api/-/pipelines/48211")
    s.bash("glab mr create --fill --target-branch main",
           "Creating merge request for feat/rate-limits into main\nhttps://gitlab.example.org/team/api/-/merge_requests/318")
    s.say("Rate limits are in: a token bucket per client key, 429 with Retry-After, tests for the bucket and the middleware. "
          "Committed and pushed; the pipeline runs and the MR !318 is open.")
    # a review by a teammate (its own transcript: it wrote notes and ran the tests)
    s.prompt("Have Revi review it")

    def review(w):
        s.bash("go test ./limits/...", "ok  \texample.org/api/limits\t0.398s", w=w)
        s.write("docs/review-notes.md", 12, w=w)
    s.subagent("revi", "Review the rate limit change", review,
               "The bucket is right. One nit: the Retry-After header rounds down; round up so clients never retry early.")
    s.say("Revi approved with one nit (Retry-After rounding).")
    s.close()
    made += 1

    # today: a bug fix with a background agent and a background build; the agent fails
    s = BoardSession(out_for(app), app, now - timedelta(hours=1, minutes=40), rng)
    s.prompt("The export button crashes on empty documents, fix it")
    s.edit("src/export/exporter.cpp", 9, 2)
    s.write("tests/export_empty_test.cpp", 30)
    s.bash("cmake --build build -j4", "[100%] Built target app")
    s.bash("ctest --test-dir build --output-on-failure", "100% tests passed, 0 tests failed out of 214")
    h = s.commit("Export: no crash on empty documents")
    s.say(f"Fixed: an empty document has no pages, the exporter now writes an empty file. Test added; committed {h}.")
    s.prompt("Benchmark the exporter in the background and build the docs")
    tid, agent = s.subagent("general-purpose", "Benchmark the exporter", lambda w: s.bash("./build/bench_export --runs 50", "Exit code 137\nKilled", error=True, w=w),
                            "The benchmark was killed (out of memory at 50 runs).", background=True)
    btid = s.tool("Bash", {"command": "make -C docs html", "description": "Build the docs", "run_in_background": True},
                  "Command running in background with ID: b7k2. Output is being written to: /tmp/b7k2.output")
    s.say("Both run in the background.")
    s.note(tid, agent, "failed", "Agent \"Benchmark the exporter\" failed", "The benchmark was killed (out of memory at 50 runs).")
    s.note(btid, "b7k2", "completed", "Build the docs completed")
    s.say("The docs built; the benchmark ran out of memory at 50 runs — worth a smaller default.")
    s.close()
    made += 1

    # today: stopped by the user, then a usage limit
    s = BoardSession(out_for(web), web, now - timedelta(minutes=55), rng, branch="chore/deps")
    s.prompt("Upgrade the web dependencies and fix what breaks")
    s.bash("npm run build", "Exit code 1\nERROR in src/charts/Line.tsx: Property 'curve' does not exist", error=True)
    s.edit("src/charts/Line.tsx", 4, 4)
    s.bash("npm test", "Tests: 3 failed, 118 passed, 121 total\nExit code 1", error=True)
    s.prompt("[Request interrupted by user]")
    s.prompt("Only the chart fix, leave the tests to Testa")
    s.edit("src/charts/Line.tsx", 2, 1)

    def tests(w):
        s.edit("src/charts/Line.test.tsx", 12, 9, w=w)
        s.bash("npm test -- charts", "Tests: 14 passed, 14 total", w=w)
    s.subagent("testa", "Fix the chart tests", tests, "Updated the snapshot and two assertions; the chart tests pass.")
    s.line({"type": "assistant", "error": "rate_limit", "isApiErrorMessage": True,
            "message": {"id": "msg_limit", "role": "assistant", "model": "<synthetic>",
                        "content": [{"type": "text", "text": "You've hit your 5-hour limit · resets 8:40pm"}]}})
    s.close()
    made += 1

    # the days before: a mix
    subjects = ["Cache the parsed config", "Log slow queries", "Retry flaky uploads", "Dark mode for the settings page",
                "Paginate the audit log", "Faster startup: lazy plugins", "Fix the CSV quoting", "Translate the onboarding"]
    for day in range(1, 7):
        for k in range(rng.randint(1, 3)):
            cwd = rng.choice([app, api, web])
            start = now - timedelta(days=day, hours=rng.randint(1, 9))
            s = BoardSession(out_for(cwd), cwd, start, rng)
            subject = rng.choice(subjects)
            s.prompt(subject)
            for _ in range(rng.randint(1, 4)):
                s.edit(f"src/{rng.choice(WORDS)}/{rng.choice(WORDS)}.cpp", rng.randint(2, 60), rng.randint(0, 20))
            ok = rng.random() > 0.25
            s.bash(rng.choice(["cmake --build build -j4", "go test ./...", "npm test"]), "all good" if ok else "Exit code 2\nFAILED", error=not ok)
            if ok:
                s.commit(subject)
                if rng.random() < 0.5:
                    s.push()
                s.say(f"{subject}: done and committed.")
            else:
                s.say(f"{subject}: the build fails; stopping here.")
                s.line({"type": "assistant", "isApiErrorMessage": True, "message": {"id": f"err{day}{k}", "role": "assistant", "model": "<synthetic>",
                        "content": [{"type": "text", "text": "API Error: 500 Internal server error"}]}})
            if rng.random() < 0.5:
                s.subagent(rng.choice(["revi", "fixo", "testa"]), f"Check {subject.lower()}", lambda w: s.bash("make test", "ok", w=w),
                           "Checked: nothing to add.")
                s.say("The check found nothing to add.")
            s.close()
            made += 1
    print(f"{made} sessions of board tasks under {home}/.claude/projects")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--home", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--sessions", type=int, default=200)
    ap.add_argument("--huge", type=int, default=3)
    ap.add_argument("--huge-mb", type=float, default=20)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--board", action="store_true", help="the Agents Board's tasks instead (see above)")
    a = ap.parse_args()
    if not a.home.startswith("/tmp/"):
        raise SystemExit("refusing: --home must be under /tmp")
    rng = random.Random(a.seed)
    if a.board:
        board_sessions(a.home, a.project, rng)
        return
    cwd = os.path.realpath(a.project)
    os.makedirs(cwd, exist_ok=True)
    slug = re.sub(r"[^A-Za-z0-9]", "-", cwd)
    out = os.path.join(a.home, ".claude", "projects", slug)
    os.makedirs(out, exist_ok=True)
    now = datetime.now(timezone.utc)
    for i in range(a.sessions):
        sid = str(uuid.UUID(int=rng.getrandbits(128)))
        start = now - timedelta(hours=i * 7 + 1)
        path = os.path.join(out, sid + ".jsonl")
        if i < a.huge:
            n = session(path, sid, cwd, start, rng, 500, True, int(a.huge_mb * 1024 * 1024))
        else:
            n = session(path, sid, cwd, start, rng, rng.randint(2, 30), False)
        ts = (start + timedelta(minutes=30)).timestamp() if i >= a.huge else (now - timedelta(minutes=i + 1)).timestamp()
        os.utime(path, (ts, ts))
        print(f"{sid} {n} turns {os.path.getsize(path) / 1e6:.1f} MB" if i < a.huge else "", end="\n" if i < a.huge else "")
    print(f"\n{a.sessions} sessions in {out}")


if __name__ == "__main__":
    main()
